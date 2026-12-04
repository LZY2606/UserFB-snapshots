// Package ratchet implements the teaching-only one-way key chain used by the
// browser lab. It is deliberately small and not a messaging protocol: there is
// no key agreement, no bidirectional ratchet, and no production security claim.
//
// Conventions (also documented in README.md):
//
//   - messageKey = HMAC-SHA256(chainKey, UTF8("message"))
//   - nextChain  = HMAC-SHA256(chainKey, UTF8("chain"))
//   - AES-256-GCM with a 12-byte all-zero nonce
//   - AAD = channelID (8 bytes) || index (uint64 big endian)
//   - frame = channelID (8) || index (uint64 big endian) || ciphertext (GCM tag included)
//
// A frame's ciphertext is exactly what Go's AEAD Seal returns, so it always
// carries a 16-byte authentication tag. Plaintext may be empty, which is why a
// frame is at least 32 bytes.
package ratchet

import (
	"bytes"
	"crypto/aes"
	"crypto/cipher"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"fmt"
	"math"
	"sync"
)

const (
	// MaxSkippedKeys is the hard limit on stored message keys for gaps.
	MaxSkippedKeys = 8
	// FrameHeaderSize is channelID(8) + index(8).
	FrameHeaderSize = 16
	// TagSize is the AES-GCM authentication tag size used by this lab.
	TagSize = 16
	// MinFrameSize is a header plus a tag-only ciphertext (empty plaintext).
	MinFrameSize = FrameHeaderSize + TagSize
	// NonceSize is the all-zero GCM nonce length.
	NonceSize = 12

	labelMessage = "message"
	labelChain   = "chain"
)

var (
	ErrFrameTooShort   = errors.New("frame too short")
	ErrChannelMismatch = errors.New("frame channel mismatch")
	ErrIndexExhausted  = errors.New("frame index space exhausted")
	ErrTooFarAhead     = errors.New("frame index exceeds remaining skipped-key capacity")
	ErrDuplicate       = errors.New("frame index already consumed")
	ErrAuthentication  = errors.New("frame authentication failed")
	ErrPersistence     = errors.New("receive state persistence failed")
	ErrPayloadMismatch = errors.New("payload changed for an existing logical message")
	ErrEmptyLogicalID  = errors.New("logical message id is required")
)

// MessageKey derives the one-use message key for the current chain step.
func MessageKey(chainKey [32]byte) [32]byte {
	return hmacLabel(chainKey, labelMessage)
}

// NextChainKey derives the chain key for the next index.
func NextChainKey(chainKey [32]byte) [32]byte {
	return hmacLabel(chainKey, labelChain)
}

func hmacLabel(chainKey [32]byte, label string) [32]byte {
	mac := hmac.New(sha256.New, chainKey[:])
	_, _ = mac.Write([]byte(label))
	var out [32]byte
	copy(out[:], mac.Sum(nil))
	return out
}

// AssociatedData returns channelID || index as big-endian uint64.
func AssociatedData(channelID [8]byte, index uint64) []byte {
	aad := make([]byte, FrameHeaderSize)
	copy(aad[:8], channelID[:])
	binary.BigEndian.PutUint64(aad[8:], index)
	return aad
}

// MakeFrame assembles the teaching wire frame.
func MakeFrame(channelID [8]byte, index uint64, ciphertext []byte) []byte {
	frame := make([]byte, FrameHeaderSize+len(ciphertext))
	copy(frame[:8], channelID[:])
	binary.BigEndian.PutUint64(frame[8:FrameHeaderSize], index)
	copy(frame[FrameHeaderSize:], ciphertext)
	return frame
}

// ParseFrame splits and validates the teaching wire frame.
func ParseFrame(frame []byte) (channelID [8]byte, index uint64, ciphertext []byte, err error) {
	if len(frame) < MinFrameSize {
		return channelID, 0, nil, fmt.Errorf("%w: %d bytes, need at least %d", ErrFrameTooShort, len(frame), MinFrameSize)
	}
	copy(channelID[:], frame[:8])
	index = binary.BigEndian.Uint64(frame[8:FrameHeaderSize])
	return channelID, index, frame[FrameHeaderSize:], nil
}

// SealMessage encrypts plaintext with a one-use message key.
func SealMessage(messageKey [32]byte, channelID [8]byte, index uint64, plaintext []byte) ([]byte, error) {
	block, err := aes.NewCipher(messageKey[:])
	if err != nil {
		return nil, err
	}
	aead, err := cipher.NewGCM(block)
	if err != nil {
		return nil, err
	}
	var nonce [NonceSize]byte // fixed by the teaching convention: all zeros
	return aead.Seal(nil, nonce[:], plaintext, AssociatedData(channelID, index)), nil
}

// OpenMessage authenticates and decrypts a ciphertext with a message key.
func OpenMessage(messageKey [32]byte, channelID [8]byte, index uint64, ciphertext []byte) ([]byte, error) {
	block, err := aes.NewCipher(messageKey[:])
	if err != nil {
		return nil, err
	}
	aead, err := cipher.NewGCM(block)
	if err != nil {
		return nil, err
	}
	var nonce [NonceSize]byte
	return aead.Open(nil, nonce[:], ciphertext, AssociatedData(channelID, index))
}

// SkippedKey is a derived message key retained for an earlier, not yet seen
// index. It is erased once a message for that index authenticates.
type SkippedKey struct {
	Index uint64
	Key   [32]byte
}

// State is the durable receive state. The channel id is session configuration,
// not chain state, so it is not stored here.
type State struct {
	NextIndex uint64
	ChainKey  [32]byte
	Skipped   []SkippedKey
}

// Clone returns a deep copy; Receive always builds candidates from clones.
func (s State) Clone() State {
	out := State{NextIndex: s.NextIndex, ChainKey: s.ChainKey}
	out.Skipped = append([]SkippedKey(nil), s.Skipped...)
	return out
}

// SkippedCount reports how many skipped keys are retained.
func (s State) SkippedCount() int { return len(s.Skipped) }

// ChainDigest is a display-safe digest of the chain key. Never display the key.
func (s State) ChainDigest() string {
	return fmt.Sprintf("%x", sha256.Sum256(s.ChainKey[:]))
}

// Store persists receive state. Save receives a candidate state and must be
// atomic: either the complete candidate is durable, or Save returns an error
// and leaves the previously persisted state untouched. Receive publishes
// plaintext only after Save succeeds.
type Store interface {
	Save(State) error
}

// MemoryStore is a simple in-process Store useful for demos and tests.
type MemoryStore struct {
	mu   sync.Mutex
	Data State
}

func (m *MemoryStore) Save(state State) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.Data = state.Clone()
	return nil
}

// Snapshot is the only receive information intended for display: counters and
// a digest, never key material or unauthenticated content.
type Snapshot struct {
	NextIndex    uint64 `json:"nextIndex"`
	SkippedCount int    `json:"skippedCount"`
	ChainDigest  string `json:"chainDigest"`
}

// Receiver holds a one-way receive chain.
type Receiver struct {
	mu        sync.Mutex
	channelID [8]byte
	state     State
	store     Store
}

// NewReceiver starts a chain at index 0 from a 32-byte root/chain key.
func NewReceiver(channelID [8]byte, rootKey []byte, store Store) (*Receiver, error) {
	if len(rootKey) != 32 {
		return nil, fmt.Errorf("root key must be 32 bytes, got %d", len(rootKey))
	}
	if store == nil {
		store = discardStore{}
	}
	var chainKey [32]byte
	copy(chainKey[:], rootKey)
	return &Receiver{
		channelID: channelID,
		state:     State{NextIndex: 0, ChainKey: chainKey},
		store:     store,
	}, nil
}

type discardStore struct{}

func (discardStore) Save(State) error { return nil }

// Snapshot returns counters and the chain digest only.
func (r *Receiver) Snapshot() Snapshot {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.snapshot()
}

func (r *Receiver) snapshot() Snapshot {
	return Snapshot{
		NextIndex:    r.state.NextIndex,
		SkippedCount: len(r.state.Skipped),
		ChainDigest:  r.state.ChainDigest(),
	}
}

// Receive authenticates one frame and, only if authentication and persistence
// both succeed, commits the advanced state and returns the plaintext.
//
// On any error the previously committed state is untouched. In particular, a
// failed authentication does not consume skipped keys, advance the chain, or
// publish plaintext. A successful authentication whose store.Save fails is
// also reverted: the caller may retry the identical ciphertext.
func (r *Receiver) Receive(frame []byte) ([]byte, error) {
	channelID, index, ciphertext, err := ParseFrame(frame)
	if err != nil {
		return nil, err
	}
	if channelID != r.channelID {
		return nil, ErrChannelMismatch
	}

	r.mu.Lock()
	defer r.mu.Unlock()

	if index >= r.state.NextIndex {
		return r.receiveForward(index, ciphertext)
	}
	return r.receiveSkipped(index, ciphertext)
}

func (r *Receiver) receiveForward(index uint64, ciphertext []byte) ([]byte, error) {
	if index == math.MaxUint64 {
		return nil, ErrIndexExhausted
	}
	distance := index - r.state.NextIndex
	remaining := uint64(MaxSkippedKeys - len(r.state.Skipped))
	// Bound the work before deriving anything. A forged far-ahead index must
	// not cause unbounded derivation or evict legally cached skipped keys.
	if distance > remaining {
		return nil, fmt.Errorf("%w: index %d, next %d, remaining capacity %d",
			ErrTooFarAhead, index, r.state.NextIndex, remaining)
	}

	candidate := r.state.Clone()
	cursor := r.state.ChainKey
	for offset := uint64(0); offset < distance; offset++ {
		var skipped [32]byte
		skipped, cursor = MessageKey(cursor), NextChainKey(cursor)
		candidate.Skipped = append(candidate.Skipped, SkippedKey{
			Index: r.state.NextIndex + offset,
			Key:   skipped,
		})
	}
	var messageKey [32]byte
	messageKey, candidate.ChainKey = MessageKey(cursor), NextChainKey(cursor)
	candidate.NextIndex = index + 1

	plaintext, err := OpenMessage(messageKey, r.channelID, index, ciphertext)
	if err != nil {
		return nil, fmt.Errorf("%w: index %d", ErrAuthentication, index)
	}
	if err := r.persist(candidate); err != nil {
		return nil, err
	}
	r.state = candidate
	return plaintext, nil
}

func (r *Receiver) receiveSkipped(index uint64, ciphertext []byte) ([]byte, error) {
	for pos := range r.state.Skipped {
		if r.state.Skipped[pos].Index != index {
			continue
		}
		plaintext, err := OpenMessage(r.state.Skipped[pos].Key, r.channelID, index, ciphertext)
		if err != nil {
			// Authentication failure: keep the skipped key so the genuine
			// late message can still succeed after a forged tag is rejected.
			return nil, fmt.Errorf("%w: index %d", ErrAuthentication, index)
		}
		candidate := r.state.Clone()
		candidate.Skipped = append(candidate.Skipped[:pos], candidate.Skipped[pos+1:]...)
		if err := r.persist(candidate); err != nil {
			return nil, err
		}
		r.state = candidate
		return plaintext, nil
	}
	return nil, fmt.Errorf("%w: index %d, next %d", ErrDuplicate, index, r.state.NextIndex)
}

func (r *Receiver) persist(candidate State) error {
	if err := r.store.Save(candidate); err != nil {
		return fmt.Errorf("%w: %v", ErrPersistence, err)
	}
	return nil
}

// SenderSnapshot is display-safe sender state.
type SenderSnapshot struct {
	NextIndex   uint64 `json:"nextIndex"`
	ChainDigest string `json:"chainDigest"`
}

type sentRecord struct {
	payload []byte
	frame   []byte
}

// Sender is the one-way send chain used to make teaching frames.
//
// A logical message id is recorded together with its ciphertext. Resending the
// same id with the same payload returns the byte-identical, previously saved
// frame without consuming another index. Resending the same id with a changed
// payload is refused; it never reuses the old index.
type Sender struct {
	mu        sync.Mutex
	channelID [8]byte
	state     State
	records   map[string]sentRecord
}

// NewSender starts a send chain at index 0.
func NewSender(channelID [8]byte, rootKey []byte) (*Sender, error) {
	if len(rootKey) != 32 {
		return nil, fmt.Errorf("root key must be 32 bytes, got %d", len(rootKey))
	}
	var chainKey [32]byte
	copy(chainKey[:], rootKey)
	return &Sender{
		channelID: channelID,
		state:     State{NextIndex: 0, ChainKey: chainKey},
		records:   make(map[string]sentRecord),
	}, nil
}

// Send encrypts a new logical message or returns the saved ciphertext on retry.
func (s *Sender) Send(logicalID string, plaintext []byte) ([]byte, error) {
	if logicalID == "" {
		return nil, ErrEmptyLogicalID
	}
	s.mu.Lock()
	defer s.mu.Unlock()

	if record, ok := s.records[logicalID]; ok {
		if !bytes.Equal(record.payload, plaintext) {
			return nil, fmt.Errorf("%w: id %q", ErrPayloadMismatch, logicalID)
		}
		return append([]byte(nil), record.frame...), nil
	}
	if s.state.NextIndex == math.MaxUint64 {
		return nil, ErrIndexExhausted
	}

	messageKey, nextChain := MessageKey(s.state.ChainKey), NextChainKey(s.state.ChainKey)
	ciphertext, err := SealMessage(messageKey, s.channelID, s.state.NextIndex, plaintext)
	if err != nil {
		return nil, err
	}
	frame := MakeFrame(s.channelID, s.state.NextIndex, ciphertext)

	// Commit only after a complete frame exists.
	s.state.ChainKey = nextChain
	s.state.NextIndex++
	s.records[logicalID] = sentRecord{
		payload: append([]byte(nil), plaintext...),
		frame:   append([]byte(nil), frame...),
	}
	return append([]byte(nil), frame...), nil
}

// Snapshot returns display-safe sender counters.
func (s *Sender) Snapshot() SenderSnapshot {
	s.mu.Lock()
	defer s.mu.Unlock()
	return SenderSnapshot{
		NextIndex:   s.state.NextIndex,
		ChainDigest: s.state.ChainDigest(),
	}
}
