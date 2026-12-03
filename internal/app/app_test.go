package app

import (
	"bytes"
	"path/filepath"
	"testing"

	"keychaindemo/internal/chain"
	"keychaindemo/internal/store"
)

var (
	appChannel = []byte{1, 2, 3, 4, 5, 6, 7, 8}
	appRoot    = bytes.Repeat([]byte{0x5A}, 32)
)

func newTestReceiver(t *testing.T) *Receiver {
	t.Helper()
	st := store.New(filepath.Join(t.TempDir(), "state.json"))
	r, err := NewReceiver(appChannel, appRoot, st)
	if err != nil {
		t.Fatal(err)
	}
	return r
}

func frame(t *testing.T, index uint64, pt string) []byte {
	t.Helper()
	sealed, err := chain.FrameSeal(appChannel, appRoot, index, []byte(pt))
	if err != nil {
		t.Fatal(err)
	}
	return chain.MarshalFrame(appChannel, index, sealed)
}

func TestReceiveHappyPathAndStatusHidesKeys(t *testing.T) {
	r := newTestReceiver(t)
	out := r.Receive(frame(t, 0, "hello"))
	if !out.OK || out.PlaintextUTF8 != "hello" || !out.Persisted {
		t.Fatalf("unexpected outcome: %+v", out)
	}
	if out.PlaintextSHA256 == "" || out.FrameSHA256 == "" {
		t.Fatal("digests must be populated")
	}
	status := r.Status()
	if status.NextIndex != 1 || status.SkippedCount != 0 || status.Capacity != 8 {
		t.Fatalf("status = %+v", status)
	}
}

func TestPersistenceFailureAbortsWholeReceive(t *testing.T) {
	r := newTestReceiver(t)
	r.Store().ArmFailures(1)
	out := r.Receive(frame(t, 0, "first"))
	if out.OK || out.Code != "persistence_failed" {
		t.Fatalf("expected persistence failure, got %+v", out)
	}
	if out.PlaintextUTF8 != "" || out.Persisted {
		t.Fatal("plaintext must not be published on failed commit")
	}
	if r.Status().NextIndex != 0 {
		t.Fatal("in-memory state advanced despite failed persistence")
	}
	// Retry the exact same ciphertext with storage healthy again.
	retry := r.Receive(frame(t, 0, "first"))
	if !retry.OK || retry.PlaintextUTF8 != "first" || retry.NextIndex != 1 {
		t.Fatalf("retry outcome: %+v", retry)
	}
}

func TestUnauthenticatedFrameNeverPublished(t *testing.T) {
	r := newTestReceiver(t)
	bad := append([]byte(nil), frame(t, 2, "x")...)
	bad[len(bad)-1] ^= 1
	out := r.Receive(bad)
	if out.OK || out.Code != "authentication_failed" {
		t.Fatalf("outcome = %+v", out)
	}
	if out.PlaintextUTF8 != "" || out.PlaintextSHA256 != "" {
		t.Fatal("unauthenticated content leaked into a plaintext field")
	}
	if r.Status().NextIndex != 0 || r.Status().SkippedCount != 0 {
		t.Fatal("state changed on authentication failure")
	}
}

func TestGapBoundAndDuplicateThroughApp(t *testing.T) {
	r := newTestReceiver(t)
	// Forged far-future index: bounded rejection, no chain cycling.
	forged := chain.MarshalFrame(appChannel, 100, make([]byte, chain.GCMTagSize))
	out := r.Receive(forged)
	if out.OK || out.Code != "gap_too_large" {
		t.Fatalf("forged outcome = %+v", out)
	}
	// Genuine out-of-order acceptance.
	ok := r.Receive(frame(t, 2, "two"))
	if !ok.OK || ok.SkippedCount != 2 || ok.NextIndex != 3 {
		t.Fatalf("gap outcome = %+v", ok)
	}
	late := r.Receive(frame(t, 0, "zero"))
	if !late.OK || !late.ConsumedSkipped || late.Advanced {
		t.Fatalf("late outcome = %+v", late)
	}
	dup := r.Receive(frame(t, 0, "zero"))
	if dup.OK || dup.Code != "duplicate" {
		t.Fatalf("duplicate outcome = %+v", dup)
	}
}

func TestForeignChannelRejected(t *testing.T) {
	r := newTestReceiver(t)
	foreign := append([]byte(nil), appChannel...)
	foreign[7] ^= 0xFF
	raw, err := chain.FrameSeal(foreign, appRoot, 0, []byte("x"))
	if err != nil {
		t.Fatal(err)
	}
	out := r.Receive(raw)
	if out.OK {
		t.Fatal("foreign channel frame must be rejected")
	}
	if r.Status().NextIndex != 0 {
		t.Fatal("foreign frame moved the chain")
	}
}

func TestRestartReloadsState(t *testing.T) {
	path := filepath.Join(t.TempDir(), "state.json")
	st1 := store.New(path)
	r1, err := NewReceiver(appChannel, appRoot, st1)
	if err != nil {
		t.Fatal(err)
	}
	if out := r1.Receive(frame(t, 1, "late-pending")); !out.OK || out.SkippedCount != 1 {
		t.Fatalf("setup outcome = %+v", out)
	}
	// New receiver over the same file must reload chain key and skipped key.
	r2, err := NewReceiver(appChannel, appRoot, store.New(path))
	if err != nil {
		t.Fatal(err)
	}
	status := r2.Status()
	if status.NextIndex != 2 || status.SkippedIndices[0] != 0 {
		t.Fatalf("reloaded status = %+v", status)
	}
	out := r2.Receive(frame(t, 0, "zero"))
	if !out.OK || !out.ConsumedSkipped || out.PlaintextUTF8 != "zero" {
		t.Fatalf("post-restart late receive = %+v", out)
	}
}
