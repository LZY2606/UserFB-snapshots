package chain

import (
	"bytes"
	"crypto/rand"
	"errors"
	"fmt"
	"testing"
)

var testChannelID = []byte{1, 2, 3, 4, 5, 6, 7, 8}
var testRootKey = bytes.Repeat([]byte{0xAB}, 32)

func mustSeal(t *testing.T, index uint64, pt []byte) []byte {
	t.Helper()
	raw, err := FrameSeal(testChannelID, testRootKey, index, pt)
	if err != nil {
		t.Fatalf("FrameSeal: %v", err)
	}
	return raw
}

func TestDerivationDeterminismAndLabels(t *testing.T) {
	k := testRootKey
	mk1 := DeriveMessageKey(k)
	nk1 := DeriveNextChainKey(k)
	if !bytes.Equal(mk1, DeriveMessageKey(append([]byte(nil), k...))) {
		t.Fatal("message key derivation is not deterministic")
	}
	if bytes.Equal(mk1, nk1) {
		t.Fatal("message and chain labels must produce distinct keys")
	}
	// RFC 5869-style sanity: HMAC-SHA256 output is 32 bytes.
	if len(mk1) != 32 || len(nk1) != 32 {
		t.Fatal("derived keys must be 32 bytes")
	}
}

func TestSealOpenRoundTrip(t *testing.T) {
	pt := []byte("teaching-bytes-0123456789")
	sealed, err := FrameSeal(testChannelID, testRootKey, 0, pt)
	if err != nil {
		t.Fatal(err)
	}
	st, err := New(testChannelID, testRootKey)
	if err != nil {
		t.Fatal(err)
	}
	spec, got, _, err := st.Receive(0, sealed)
	if err != nil {
		t.Fatalf("Receive: %v", err)
	}
	if !bytes.Equal(got, pt) {
		t.Fatalf("plaintext mismatch: %q", got)
	}
	st.Commit(spec)
	if st.NextIndex() != 1 {
		t.Fatalf("next index = %d, want 1", st.NextIndex())
	}
}

func TestFrameRoundTrip(t *testing.T) {
	sealed := bytes.Repeat([]byte{0xCC}, 40)
	raw := MarshalFrame(testChannelID, 4242, sealed)
	if len(raw) != FrameHeaderSize+40 {
		t.Fatalf("frame size = %d", len(raw))
	}
	ch, idx, body, err := ParseFrame(raw)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(ch, testChannelID) || idx != 4242 || !bytes.Equal(body, sealed) {
		t.Fatal("frame fields mismatch")
	}
	if _, _, _, err := ParseFrame(raw[:FrameHeaderSize+15]); !errors.Is(err, ErrMalformedFrame) {
		t.Fatalf("short frame err = %v, want ErrMalformedFrame", err)
	}
}

func TestSpeculativeFailureDoesNotMutate(t *testing.T) {
	st, _ := New(testChannelID, testRootKey)
	good := mustSeal(t, 3, []byte("x"))
	bad := append([]byte(nil), good...)
	bad[len(bad)-1] ^= 1 // flip a GCM tag byte

	if _, _, _, err := st.Receive(3, bad); !errors.Is(err, ErrAuthentication) {
		t.Fatalf("err = %v, want ErrAuthentication", err)
	}
	if st.NextIndex() != 0 || st.SkippedCount() != 0 {
		t.Fatalf("state mutated by failed auth: %s", st.Describe())
	}
	// The same index with the authentic frame now works.
	spec, _, meta, err := st.Receive(3, good)
	if err != nil {
		t.Fatalf("authentic frame after failure: %v", err)
	}
	st.Commit(spec)
	if !meta.Advanced || st.NextIndex() != 4 || st.SkippedCount() != 3 {
		t.Fatalf("unexpected state: %s", st.Describe())
	}
}

func TestOutOfOrderAndDuplicate(t *testing.T) {
	st, _ := New(testChannelID, testRootKey)
	frames := map[uint64][]byte{}
	for i := uint64(0); i < 3; i++ {
		frames[i] = mustSeal(t, i, []byte(fmt.Sprintf("m%d", i)))
	}

	accept := func(index uint64) {
		t.Helper()
		spec, _, _, err := st.Receive(index, frames[index])
		if err != nil {
			t.Fatalf("Receive(%d): %v", index, err)
		}
		st.Commit(spec)
	}

	accept(2) // buffers 0,1; frontier -> 3
	if got := st.SkippedIndices(); len(got) != 2 || got[0] != 0 || got[1] != 1 {
		t.Fatalf("skipped indices = %v", got)
	}
	accept(0) // consumes skipped key 0
	if st.SkippedCount() != 1 {
		t.Fatalf("skipped count = %d, want 1", st.SkippedCount())
	}
	// Replay of 0 is now a duplicate: its skipped key was consumed.
	if _, _, _, err := st.Receive(0, frames[0]); !errors.Is(err, ErrDuplicate) {
		t.Fatalf("replay err = %v, want ErrDuplicate", err)
	}
	accept(1)
	if st.SkippedCount() != 0 || st.NextIndex() != 3 {
		t.Fatalf("final state = %s", st.Describe())
	}
	if _, _, _, err := st.Receive(2, frames[2]); !errors.Is(err, ErrDuplicate) {
		t.Fatalf("frontier replay err = %v, want ErrDuplicate", err)
	}
}

func TestGapBoundIsBounded(t *testing.T) {
	st, _ := New(testChannelID, testRootKey)

	// Gap exactly equal to capacity (8) is admitted into GCM verification.
	garbage := make([]byte, GCMTagSize)
	_, _, _, err := st.Receive(8, garbage)
	if !errors.Is(err, ErrAuthentication) {
		t.Fatalf("gap 8 err = %v, want ErrAuthentication", err)
	}
	if st.NextIndex() != 0 || st.SkippedCount() != 0 {
		t.Fatal("failed speculative receive must not leave cached keys")
	}

	// Gap 9 is refused without derivation.
	_, _, _, err = st.Receive(9, garbage)
	if !errors.Is(err, ErrGapTooLarge) {
		t.Fatalf("gap 9 err = %v, want ErrGapTooLarge", err)
	}
	// A forged astronomically large index is also bounded.
	_, _, _, err = st.Receive(1<<63, garbage)
	if !errors.Is(err, ErrGapTooLarge) {
		t.Fatalf("huge gap err = %v, want ErrGapTooLarge", err)
	}

	// Fill four legitimate slots, then the remaining capacity must shrink.
	good4 := mustSeal(t, 3, []byte("hole"))
	spec, _, _, err := st.Receive(3, good4)
	if err != nil {
		t.Fatal(err)
	}
	st.Commit(spec) // 3 skipped keys buffered, frontier 4
	if st.RemainingCapacity() != 5 {
		t.Fatalf("remaining = %d, want 5", st.RemainingCapacity())
	}
	_, _, _, err = st.Receive(10, garbage) // gap 6 > remaining 5
	if !errors.Is(err, ErrGapTooLarge) {
		t.Fatalf("shrunk capacity err = %v, want ErrGapTooLarge", err)
	}
	if st.SkippedCount() != 3 {
		t.Fatal("forged frame must not evict legitimate cache entries")
	}
}

func TestAAdBindsIndexAndChannel(t *testing.T) {
	sealed, _ := FrameSeal(testChannelID, testRootKey, 1, []byte("aad"))

	// Same key material but a different channel id: AAD mismatch fails auth.
	other := append([]byte(nil), testChannelID...)
	other[0] ^= 1
	st, _ := New(other, testRootKey)
	if _, _, _, err := st.Receive(1, sealed); !errors.Is(err, ErrAuthentication) {
		t.Fatalf("foreign channel err = %v, want ErrAuthentication", err)
	}
}

func TestSenderRetryAndIndexReuse(t *testing.T) {
	s, err := NewSender(testChannelID, testRootKey)
	if err != nil {
		t.Fatal(err)
	}
	first, idx, err := s.Seal("L1", []byte("payload"))
	if err != nil || idx != 0 {
		t.Fatalf("first seal: idx=%d err=%v", idx, err)
	}
	retried, err := s.Retry("L1")
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(retried, first) {
		t.Fatal("retry must return the exact saved ciphertext")
	}
	second, idx2, err := s.Seal("L2", []byte("other"))
	if err != nil || idx2 != 1 {
		t.Fatalf("second seal: idx=%d err=%v", idx2, err)
	}
	if bytes.Equal(first, second) {
		t.Fatal("different logical messages must produce different frames")
	}
	if _, _, err := s.Seal("L1", []byte("changed")); err == nil {
		t.Fatal("reusing a logical id with a new payload must be rejected")
	} else {
		var mismatch *RetryMismatchError
		if !errors.As(err, &mismatch) {
			t.Fatalf("err type = %T, want RetryMismatchError", err)
		}
	}
	if _, err := s.Retry("nope"); !errors.Is(err, ErrUnknownMessage) {
		t.Fatalf("unknown retry err = %v, want ErrUnknownMessage", err)
	}
}

func TestExportImportRoundTrip(t *testing.T) {
	st, _ := New(testChannelID, testRootKey)
	spec, _, _, err := st.Receive(4, mustSeal(t, 4, []byte("rt")))
	if err != nil {
		t.Fatal(err)
	}
	st.Commit(spec) // skips 0..3, frontier 5

	chHex, keyHex, next, skipped := st.Export()
	restored, err := Import(chHex, keyHex, next, skipped)
	if err != nil {
		t.Fatal(err)
	}
	if restored.NextIndex() != 5 || restored.SkippedCount() != 4 {
		t.Fatalf("restored state = %s", restored.Describe())
	}
	// A late frame at index 2 still authenticates after the round trip.
	late := mustSeal(t, 2, []byte("late"))
	spec2, pt, _, err := restored.Receive(2, late)
	if err != nil {
		t.Fatalf("late receive after restore: %v", err)
	}
	if string(pt) != "late" {
		t.Fatalf("plaintext = %q", pt)
	}
	restored.Commit(spec2)
	if restored.SkippedCount() != 3 {
		t.Fatalf("post-consume state = %s", restored.Describe())
	}
}

func TestNonceIsTwelveZeroBytes(t *testing.T) {
	// Independent GCM seal with an explicit zero nonce must match Seal.
	msgKey := DeriveMessageKey(testRootKey)
	sealed, err := Seal(msgKey, EncodeAAD(testChannelID, 0), []byte("z"))
	if err != nil {
		t.Fatal(err)
	}
	g, _ := gcmFor(msgKey)
	want := g.Seal(nil, make([]byte, NonceSize), []byte("z"), EncodeAAD(testChannelID, 0))
	if !bytes.Equal(sealed, want) {
		t.Fatal("Seal must use the fixed twelve-zero-byte nonce")
	}
}

func TestRandomPayloadInterop(t *testing.T) {
	// Fuzz-ish check: random lengths/payloads all round trip.
	st, _ := New(testChannelID, testRootKey)
	for i := uint64(0); i < 16; i++ {
		pt := make([]byte, 1+int(i*7))
		if _, err := rand.Read(pt); err != nil {
			t.Fatal(err)
		}
		sealed, err := FrameSeal(testChannelID, testRootKey, i, pt)
		if err != nil {
			t.Fatal(err)
		}
		spec, got, _, err := st.Receive(i, sealed)
		if err != nil {
			t.Fatalf("iter %d: %v", i, err)
		}
		if !bytes.Equal(got, pt) {
			t.Fatalf("iter %d: plaintext mismatch", i)
		}
		st.Commit(spec)
	}
}
