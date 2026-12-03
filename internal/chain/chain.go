// Package chain implements a teaching-only one-way key chain (symmetric ratchet
// demo). It is NOT a Signal implementation and contains no key agreement,
// Diffie-Hellman operation, or double ratchet.
//
// Per step at chain index n:
//
//	msgKey  = HMAC-SHA256(chainKey_n, "message")
//	nextKey = HMAC-SHA256(chainKey_n, "chain")
//
// The message key encrypts exactly one frame at that index with AES-256-GCM,
// a 12-byte all-zero nonce, and AAD = channelID || index (big endian uint64).
package chain

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/hmac"
	"crypto/sha256"
	"errors"
	"fmt"
)

const (
	// KeySize is the size of every chain key and message key in bytes.
	KeySize = 32
	// NonceSize is the fixed 12-byte GCM nonce: twelve zero bytes.
	NonceSize = 12
	// GCMTagSize is the standard GCM authentication tag length.
	GCMTagSize = 16
	// MaxSkipped is the maximum number of skipped message keys that may be
	// held at once while waiting for out-of-order delivery.
	MaxSkipped = 8
	// ChannelIDSize is the fixed width of a channel identifier.
	ChannelIDSize = 8

	labelMessage = "message"
	labelChain   = "chain"
)

// Sentinel errors. All of them are stable, comparable values so callers can
// classify rejections without parsing strings.
var (
	ErrBadRootKey     = errors.New("chain: root key must be 32 bytes")
	ErrBadChannelID   = errors.New("chain: channel id must be 8 bytes")
	ErrFrameTooSmall  = errors.New("chain: frame shorter than 16-byte GCM tag")
	ErrAuthentication = errors.New("chain: authentication failed: wrong key, tampered ciphertext or AAD mismatch")
	ErrGapTooLarge    = errors.New("chain: index gap exceeds remaining skipped-key capacity (max 8)")
	ErrDuplicate      = errors.New("chain: duplicate frame: skipped key for this index was already consumed")
)

// hmacSHA256 returns HMAC-SHA256(key, label). The output is always 32 bytes.
func hmacSHA256(key []byte, label string) []byte {
	m := hmac.New(sha256.New, key)
	m.Write([]byte(label))
	return m.Sum(nil)
}

// DeriveMessageKey derives the one-time message key for a chain key.
func DeriveMessageKey(chainKey []byte) []byte {
	return hmacSHA256(chainKey, labelMessage)
}

// DeriveNextChainKey advances the chain by one step.
func DeriveNextChainKey(chainKey []byte) []byte {
	return hmacSHA256(chainKey, labelChain)
}

// EncodeAAD builds the GCM additional authenticated data:
// channelID (8 bytes) followed by the index as a big-endian uint64.
func EncodeAAD(channelID []byte, index uint64) []byte {
	aad := make([]byte, ChannelIDSize+8)
	copy(aad, channelID)
	aad[8] = byte(index >> 56)
	aad[9] = byte(index >> 48)
	aad[10] = byte(index >> 40)
	aad[11] = byte(index >> 32)
	aad[12] = byte(index >> 24)
	aad[13] = byte(index >> 16)
	aad[14] = byte(index >> 8)
	aad[15] = byte(index)
	return aad
}

func gcmFor(msgKey []byte) (cipher.AEAD, error) {
	block, err := aes.NewCipher(msgKey)
	if err != nil {
		return nil, err
	}
	return cipher.NewGCM(block) // standard 12-byte nonce, 16-byte tag
}

// Seal encrypts plaintext with AES-256-GCM under msgKey using the fixed
// all-zero 12-byte nonce and the given AAD. The returned slice is ciphertext
// with the 16-byte GCM tag appended, exactly as Go's AEAD.Seal does.
func Seal(msgKey, aad, plaintext []byte) ([]byte, error) {
	g, err := gcmFor(msgKey)
	if err != nil {
		return nil, err
	}
	nonce := make([]byte, NonceSize)
	return g.Seal(nil, nonce, plaintext, aad), nil
}

// Open authenticates and decrypts a frame body. It returns ErrAuthentication
// rather than cipher.ErrOpen when the tag does not verify, so callers never
// treat unauthenticated bytes as plaintext.
func Open(msgKey, aad, sealed []byte) ([]byte, error) {
	if len(sealed) < GCMTagSize {
		return nil, ErrFrameTooSmall
	}
	g, err := gcmFor(msgKey)
	if err != nil {
		return nil, err
	}
	nonce := make([]byte, NonceSize)
	pt, err := g.Open(nil, nonce, sealed, aad)
	if err != nil {
		return nil, ErrAuthentication
	}
	return pt, nil
}

// skippedKey is a buffered message key for a not-yet-delivered future index.
type skippedKey struct {
	index  uint64
	msgKey []byte
}

// State is the receiver-side chain state. The zero value is not usable;
// construct it with New.
type State struct {
	channelID []byte
	chainKey  []byte // chain key for step NextIndex
	nextIndex uint64
	skipped   []skippedKey
}

// New creates receiver state from a channel id and the 32-byte root (initial
// chain) key supplied by the sample material.
func New(channelID, rootKey []byte) (*State, error) {
	if len(rootKey) != KeySize {
		return nil, ErrBadRootKey
	}
	if len(channelID) != ChannelIDSize {
		return nil, ErrBadChannelID
	}
	s := &State{
		channelID: append([]byte(nil), channelID...),
		chainKey:  append([]byte(nil), rootKey...),
		nextIndex: 0,
	}
	return s, nil
}

// ChannelID returns a copy of the bound channel identifier.
func (s *State) ChannelID() []byte { return append([]byte(nil), s.channelID...) }

// NextIndex is the smallest index that has not been fully processed.
func (s *State) NextIndex() uint64 { return s.nextIndex }

// SkippedCount reports how many skipped message keys are buffered.
func (s *State) SkippedCount() int { return len(s.skipped) }

// SkippedIndices returns the buffered indices in derivation order.
func (s *State) SkippedIndices() []uint64 {
	out := make([]uint64, 0, len(s.skipped))
	for _, k := range s.skipped {
		out = append(out, k.index)
	}
	return out
}

// RemainingCapacity reports how many more skipped keys fit (0..MaxSkipped).
func (s *State) RemainingCapacity() int { return MaxSkipped - len(s.skipped) }

// clone returns an independent deep copy used to keep failed receives
// transactional: all speculative work happens on the clone.
func (s *State) clone() *State {
	c := &State{
		channelID: append([]byte(nil), s.channelID...),
		chainKey:  append([]byte(nil), s.chainKey...),
		nextIndex: s.nextIndex,
		skipped:   make([]skippedKey, len(s.skipped)),
	}
	for i, k := range s.skipped {
		c.skipped[i] = skippedKey{index: k.index, msgKey: append([]byte(nil), k.msgKey...)}
	}
	return c
}

// findSkipped returns the position of a buffered key at index, or -1.
func (s *State) findSkipped(index uint64) int {
	for i := range s.skipped {
		if s.skipped[i].index == index {
			return i
		}
	}
	return -1
}

// classify validates an incoming index against the current state. It performs
// no key derivation and no state mutation, so a forged far-future index is
// rejected in constant bounded work without cycling the chain.
func (s *State) classify(index uint64) error {
	switch {
	case index < s.nextIndex:
		// An index behind the frontier can only be valid if its skipped key
		// is still buffered. Once consumed (late message already delivered),
		// a retransmission is a duplicate and must be rejected.
		if s.findSkipped(index) >= 0 {
			return nil
		}
		return ErrDuplicate
	case index == s.nextIndex:
		return nil
	default: // index > nextIndex: a gap would have to be buffered
		gap := index - s.nextIndex
		if gap > uint64(s.RemainingCapacity()) {
			return ErrGapTooLarge
		}
		return nil
	}
}

// AcceptResult reports the outcome of a successful Receive. Committed state
// lives on the receiver itself; Plaintext is only populated after successful
// GCM authentication AND successful persistence (see Receiver).
type AcceptResult struct {
	Index         uint64
	Plaintext     []byte
	Consumed      bool // true if a buffered skipped key was consumed (late frame)
	Advanced      bool // true if the chain frontier moved forward
	NextIndex     uint64
	SkippedCount  int
	BufferedCount int
}

// Receive authenticates one frame on a speculative copy of the state. It never
// mutates s: the caller applies the returned commit only after persistence
// succeeds. plaintext is therefore untrusted output until Commit runs.
//
// sealed is the ciphertext including the 16-byte GCM tag; the AAD is rebuilt
// from the bound channel id and the frame index, so a tampered index cannot
// authenticate.
func (s *State) Receive(index uint64, sealed []byte) (spec *State, plaintext []byte, meta AcceptResult, err error) {
	if err = s.classify(index); err != nil {
		return nil, nil, AcceptResult{}, err
	}

	spec = s.clone()
	aad := EncodeAAD(spec.channelID, index)

	if pos := spec.findSkipped(index); pos >= 0 {
		// Late (or retransmitted-before-consumption) frame: use the stored key.
		key := spec.skipped[pos].msgKey
		plaintext, err = Open(key, aad, sealed)
		if err != nil {
			return nil, nil, AcceptResult{}, err
		}
		// Authenticated: consume the skipped key. A later replay now finds no
		// buffered key and is rejected as a duplicate.
		spec.skipped = append(spec.skipped[:pos], spec.skipped[pos+1:]...)
		return spec, plaintext, AcceptResult{
			Index: index, Consumed: true,
			NextIndex: spec.nextIndex, SkippedCount: len(spec.skipped),
			BufferedCount: len(spec.skipped),
		}, nil
	}

	// index >= nextIndex. Walk the chain on the copy only, deriving skipped
	// message keys for every hole. The gap was already bounded by classify,
	// so this loop can run at most MaxSkipped times.
	work := spec.chainKey
	for spec.nextIndex < index {
		msgKey := DeriveMessageKey(work)
		spec.skipped = append(spec.skipped, skippedKey{index: spec.nextIndex, msgKey: msgKey})
		work = DeriveNextChainKey(work)
		spec.nextIndex++
	}
	// spec.nextIndex == index: derive this step's message key and advance.
	msgKey := DeriveMessageKey(work)
	plaintext, err = Open(msgKey, aad, sealed)
	if err != nil {
		// Authentication failed: discard the whole speculative copy. The
		// real chain never advanced and no legitimate cache entry changed.
		return nil, nil, AcceptResult{}, err
	}
	spec.chainKey = DeriveNextChainKey(work)
	spec.nextIndex = index + 1
	return spec, plaintext, AcceptResult{
		Index: index, Advanced: true,
		NextIndex: spec.nextIndex, SkippedCount: len(spec.skipped),
		BufferedCount: len(spec.skipped),
	}, nil
}

// Commit replaces the receiver state with an authenticated speculative state.
func (s *State) Commit(spec *State) {
	*s = *spec
}

// FrameSeal is a sender-side helper: it walks rootKey forward index steps and
// seals plaintext under that step's message key. It allocates no retained
// state and performs at most index+1 HMAC operations; callers in this demo
// only use small indices.
func FrameSeal(channelID, rootKey []byte, index uint64, plaintext []byte) (sealed []byte, err error) {
	if len(rootKey) != KeySize {
		return nil, ErrBadRootKey
	}
	if len(channelID) != ChannelIDSize {
		return nil, ErrBadChannelID
	}
	chainKey := append([]byte(nil), rootKey...)
	for i := uint64(0); i < index; i++ {
		chainKey = DeriveNextChainKey(chainKey)
	}
	msgKey := DeriveMessageKey(chainKey)
	return Seal(msgKey, EncodeAAD(channelID, index), plaintext)
}

// Describe gives a short human-readable summary of a state for the UI, which
// deliberately shows counts and digests rather than key material.
func (s *State) Describe() string {
	return fmt.Sprintf("nextIndex=%d skipped=%d/%d", s.nextIndex, len(s.skipped), MaxSkipped)
}
