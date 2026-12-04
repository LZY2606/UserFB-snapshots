package ratchet

import (
	"bytes"
	"crypto/aes"
	"crypto/cipher"
	"crypto/hmac"
	"crypto/sha256"
	"errors"
	"fmt"
	"testing"
)

var (
	testChannel = [8]byte{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08}
	testRoot    = []byte{
		0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
		0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
		0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
		0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
	}
)

type flakyStore struct {
	fail   bool
	saves  int
	failed int
	data   State
}

func (f *flakyStore) Save(state State) error {
	if f.fail {
		f.failed++
		return errors.New("simulated persistence failure")
	}
	f.saves++
	f.data = state.Clone()
	return nil
}

func mustSender(t *testing.T) *Sender {
	t.Helper()
	s, err := NewSender(testChannel, testRoot)
	if err != nil {
		t.Fatal(err)
	}
	return s
}

func mustReceiver(t *testing.T, store Store) *Receiver {
	t.Helper()
	r, err := NewReceiver(testChannel, testRoot, store)
	if err != nil {
		t.Fatal(err)
	}
	return r
}

func send(t *testing.T, s *Sender, id, plaintext string) []byte {
	t.Helper()
	frame, err := s.Send(id, []byte(plaintext))
	if err != nil {
		t.Fatalf("send %q: %v", id, err)
	}
	return frame
}

// fourFrames returns genuine frames for indices 0..3.
func fourFrames(t *testing.T) [4][]byte {
	t.Helper()
	s := mustSender(t)
	return [4][]byte{
		send(t, s, "m0", "zero"),
		send(t, s, "m1", "one"),
		send(t, s, "m2", "two"),
		send(t, s, "m3", "three"),
	}
}

func TestDerivationConventions(t *testing.T) {
	var chain [32]byte
	copy(chain[:], testRoot)

	wantMessage := hmacSHA256(chain[:], []byte("message"))
	wantNext := hmacSHA256(chain[:], []byte("chain"))
	if got := MessageKey(chain); got != wantMessage {
		t.Fatalf("message key mismatch\n got %x\nwant %x", got, wantMessage)
	}
	if got := NextChainKey(chain); got != wantNext {
		t.Fatalf("chain key mismatch\n got %x\nwant %x", got, wantNext)
	}
	wantAAD := []byte{1, 2, 3, 4, 5, 6, 7, 8, 0, 0, 0, 0, 0, 0, 0, 0}
	if got := AssociatedData(testChannel, 0); !bytes.Equal(got, wantAAD) {
		t.Fatalf("AAD mismatch got %x want %x", got, wantAAD)
	}
	aad7 := AssociatedData(testChannel, 7)
	if !bytes.Equal(aad7[8:], []byte{0, 0, 0, 0, 0, 0, 0, 7}) {
		t.Fatalf("index encoding is not big endian: %x", aad7)
	}
}

func hmacSHA256(key, label []byte) [32]byte {
	mac := hmac.New(sha256.New, key)
	mac.Write(label)
	var out [32]byte
	copy(out[:], mac.Sum(nil))
	return out
}

// TestSealMatchesIndependentAESGCM checks the documented all-zero nonce and
// AAD conventions against a second standard-library instantiation.
func TestSealMatchesIndependentAESGCM(t *testing.T) {
	var chain [32]byte
	copy(chain[:], testRoot)
	messageKey := MessageKey(chain)
	index := uint64(9)
	plaintext := []byte("teaching bytes")

	ciphertext, err := SealMessage(messageKey, testChannel, index, plaintext)
	if err != nil {
		t.Fatal(err)
	}
	block, _ := aes.NewCipher(messageKey[:])
	aead, _ := cipher.NewGCM(block)
	var nonce [12]byte
	manual := aead.Seal(nil, nonce[:], plaintext, AssociatedData(testChannel, index))
	if !bytes.Equal(ciphertext, manual) {
		t.Fatalf("ciphertext mismatch\n got %x\nwant %x", ciphertext, manual)
	}
	frame := MakeFrame(testChannel, index, ciphertext)
	if got, want := len(frame), 16+len(plaintext)+16; got != want {
		t.Fatalf("frame length = %d, want %d", got, want)
	}
	gotChannel, gotIndex, gotCT, err := ParseFrame(frame)
	if err != nil || gotChannel != testChannel || gotIndex != index || !bytes.Equal(gotCT, ciphertext) {
		t.Fatalf("parse round trip failed: %x %d %v", gotChannel, gotIndex, err)
	}
}

func TestNormalBadTagLeavesStateUntouched(t *testing.T) {
	frames := fourFrames(t)
	bad := append([]byte(nil), frames[0]...)
	bad[len(bad)-1] ^= 0xff // corrupt the trailing GCM tag byte

	store := &flakyStore{}
	r := mustReceiver(t, store)
	before := r.Snapshot()
	if _, err := r.Receive(bad); !errors.Is(err, ErrAuthentication) {
		t.Fatalf("got %v, want authentication failure", err)
	}
	after := r.Snapshot()
	if after.NextIndex != 0 || after.SkippedCount != 0 || after.ChainDigest != before.ChainDigest {
		t.Fatalf("state advanced on bad tag: before %+v after %+v", before, after)
	}
	if store.saves != 0 {
		t.Fatalf("persisted %d times on bad tag", store.saves)
	}
	// The genuine frame still verifies at the untouched index 0.
	if got, err := r.Receive(frames[0]); err != nil || string(got) != "zero" {
		t.Fatalf("genuine frame after bad tag: %q, %v", got, err)
	}
}

func TestOutOfOrderDeliveryAndDuplicateRejection(t *testing.T) {
	frames := fourFrames(t)
	r := mustReceiver(t, &flakyStore{})

	order := []struct {
		index     int
		plaintext string
	}{{2, "two"}, {0, "zero"}, {1, "one"}}
	for _, step := range order {
		got, err := r.Receive(frames[step.index])
		if err != nil {
			t.Fatalf("deliver %d: %v", step.index, err)
		}
		if string(got) != step.plaintext {
			t.Fatalf("deliver %d = %q", step.index, got)
		}
	}
	if _, err := r.Receive(frames[0]); !errors.Is(err, ErrDuplicate) {
		t.Fatalf("repeat index 0: got %v, want duplicate rejection", err)
	}
	if snap := r.Snapshot(); snap.NextIndex != 3 || snap.SkippedCount != 0 {
		t.Fatalf("unexpected final state %+v", snap)
	}
}

func TestLateMessageConsumesSkippedKeyOnlyAfterAuth(t *testing.T) {
	frames := fourFrames(t)
	store := &flakyStore{}
	r := mustReceiver(t, store)
	if _, err := r.Receive(frames[3]); err != nil {
		t.Fatal(err)
	}
	if got := r.Snapshot().SkippedCount; got != 3 {
		t.Fatalf("skipped count = %d, want 3", got)
	}

	// A forged late frame for index 2 must not consume its skipped key.
	tampered := append([]byte(nil), frames[2]...)
	tampered[len(tampered)-1] ^= 0x01
	if _, err := r.Receive(tampered); !errors.Is(err, ErrAuthentication) {
		t.Fatalf("tampered late frame: %v", err)
	}
	if got := r.Snapshot().SkippedCount; got != 3 {
		t.Fatalf("forged late frame consumed a key, count = %d", got)
	}

	// Genuine late frames consume exactly one skipped key each.
	late := []struct {
		frame []byte
		text  string
	}{{frames[0], "zero"}, {frames[1], "one"}, {frames[2], "two"}}
	for _, step := range late {
		got, err := r.Receive(step.frame)
		if err != nil {
			t.Fatal(err)
		}
		if string(got) != step.text {
			t.Fatalf("late frame = %q, want %q", got, step.text)
		}
	}
	if got := r.Snapshot().SkippedCount; got != 0 {
		t.Fatalf("skipped count after late delivery = %d, want 0", got)
	}
	// They are now duplicates.
	for _, step := range late {
		if _, err := r.Receive(step.frame); !errors.Is(err, ErrDuplicate) {
			t.Fatalf("repeat late index: got %v, want duplicate", err)
		}
	}
}

func TestFarAheadIndexesAreBounded(t *testing.T) {
	s := mustSender(t)
	var frames [8][]byte
	for i := range frames {
		frames[i] = send(t, s, fmt.Sprintf("m%d", i), fmt.Sprintf("text-%d", i))
	}
	store := &flakyStore{}
	r := mustReceiver(t, store)

	ct0 := frames[0][FrameHeaderSize:]
	if _, err := r.Receive(MakeFrame(testChannel, 9, ct0)); !errors.Is(err, ErrTooFarAhead) {
		t.Fatalf("index 9: got %v, want ErrTooFarAhead", err)
	}
	if store.saves != 0 {
		t.Fatal("persisted on rejected far-ahead frame")
	}
	if snap := r.Snapshot(); snap.NextIndex != 0 || snap.SkippedCount != 0 {
		t.Fatalf("state moved on rejected far-ahead frame: %+v", snap)
	}

	// Fill the skipped cache legally: delivering index 8 creates 8 skipped
	// message keys for indices 0..7.
	chain := ChainAt(t, 8)
	ct8, err := SealMessage(MessageKey(chain), testChannel, 8, []byte("eighth"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := r.Receive(MakeFrame(testChannel, 8, ct8)); err != nil {
		t.Fatalf("deliver index 8: %v", err)
	}
	if got := r.Snapshot().SkippedCount; got != 8 {
		t.Fatalf("skipped count = %d, want 8", got)
	}

	// With the cache full, any further gap must be rejected and the cached
	// keys retained. A forged index 9 cannot evict them.
	// Next index is 9 and the cache is full, so index 10 (one gap step) must
	// be rejected before any derivation.
	if _, err := r.Receive(MakeFrame(testChannel, 10, ct8)); !errors.Is(err, ErrTooFarAhead) {
		t.Fatalf("gap with full cache: got %v, want ErrTooFarAhead", err)
	}
	if got := r.Snapshot().SkippedCount; got != 8 {
		t.Fatalf("cached keys evicted, count = %d", got)
	}

	// The 8 cached keys are still usable individually.
	for i := 0; i < 8; i++ {
		got, err := r.Receive(frames[i])
		if err != nil {
			t.Fatalf("cached key %d: %v", i, err)
		}
		if want := fmt.Sprintf("text-%d", i); string(got) != want {
			t.Fatalf("cached key %d = %q, want %q", i, got, want)
		}
	}
}

func TestPersistenceFailureDoesNotCommit(t *testing.T) {
	frames := fourFrames(t)
	store := &flakyStore{fail: true}
	r := mustReceiver(t, store)
	if _, err := r.Receive(frames[0]); !errors.Is(err, ErrPersistence) {
		t.Fatalf("got %v, want persistence error", err)
	}
	if r.Snapshot().NextIndex != 0 || r.Snapshot().SkippedCount != 0 {
		t.Fatal("chain advanced despite persistence failure")
	}
	store.fail = false
	got, err := r.Receive(frames[0])
	if err != nil {
		t.Fatalf("retry: %v", err)
	}
	if string(got) != "zero" {
		t.Fatalf("retry plaintext = %q", got)
	}
	if store.saves != 1 || store.failed != 1 {
		t.Fatalf("store saves=%d failed=%d", store.saves, store.failed)
	}
	if store.data.NextIndex != 1 {
		t.Fatalf("persisted next index = %d", store.data.NextIndex)
	}
}

func TestPersistenceFailureOnLateMessageKeepsSkippedKey(t *testing.T) {
	frames := fourFrames(t)
	store := &flakyStore{}
	r := mustReceiver(t, store)
	if _, err := r.Receive(frames[3]); err != nil {
		t.Fatal(err)
	}
	store.fail = true
	if _, err := r.Receive(frames[0]); !errors.Is(err, ErrPersistence) {
		t.Fatalf("got %v, want persistence error", err)
	}
	if got := r.Snapshot().SkippedCount; got != 3 {
		t.Fatalf("skipped key consumed despite persistence failure: %d", got)
	}
	store.fail = false
	got, err := r.Receive(frames[0])
	if err != nil || string(got) != "zero" {
		t.Fatalf("retry late frame: %q, %v", got, err)
	}
	if got := r.Snapshot().SkippedCount; got != 2 {
		t.Fatalf("skipped count = %d, want 2", got)
	}
}

func TestSenderRetryReturnsSavedCiphertext(t *testing.T) {
	s := mustSender(t)
	first := send(t, s, "logical-1", "hello")
	second, err := s.Send("logical-1", []byte("hello"))
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(first, second) {
		t.Fatal("retry of same logical message returned different ciphertext")
	}
	if _, err := s.Send("logical-1", []byte("changed")); !errors.Is(err, ErrPayloadMismatch) {
		t.Fatalf("changed payload: %v, want ErrPayloadMismatch", err)
	}
	next := send(t, s, "logical-2", "world")
	if indexOf(t, next) != 1 {
		t.Fatal("new message did not use the next index")
	}
	if s.Snapshot().NextIndex != 2 {
		t.Fatalf("sender next index = %d", s.Snapshot().NextIndex)
	}
}

func indexOf(t *testing.T, frame []byte) uint64 {
	t.Helper()
	_, index, _, err := ParseFrame(frame)
	if err != nil {
		t.Fatal(err)
	}
	return index
}

func TestSmallAndMalformedFrames(t *testing.T) {
	if _, _, _, err := ParseFrame(make([]byte, 31)); !errors.Is(err, ErrFrameTooShort) {
		t.Fatalf("got %v, want ErrFrameTooShort", err)
	}
	other := [8]byte{9, 9, 9, 9, 9, 9, 9, 9}
	r := mustReceiver(t, &flakyStore{})
	frame := MakeFrame(other, 0, make([]byte, TagSize))
	if _, err := r.Receive(frame); !errors.Is(err, ErrChannelMismatch) {
		t.Fatalf("got %v, want ErrChannelMismatch", err)
	}
}

func TestEmptyPlaintextFrame(t *testing.T) {
	s := mustSender(t)
	frame, err := s.Send("empty", nil)
	if err != nil {
		t.Fatal(err)
	}
	if len(frame) != MinFrameSize {
		t.Fatalf("empty frame length = %d", len(frame))
	}
	r := mustReceiver(t, &flakyStore{})
	got, err := r.Receive(frame)
	if err != nil || len(got) != 0 {
		t.Fatalf("empty plaintext receive: %v %v", got, err)
	}
}

// ChainAt derives the chain key held by the sender just before index.
func ChainAt(t *testing.T, index uint64) [32]byte {
	t.Helper()
	var chain [32]byte
	copy(chain[:], testRoot)
	for i := uint64(0); i < index; i++ {
		chain = NextChainKey(chain)
	}
	return chain
}
