package chain

import "errors"

// ErrUnknownMessage is returned when no sealed frame exists for a message id.
var ErrUnknownMessage = errors.New("chain: no saved ciphertext for this logical message id")

// Sender is the stateless-ish sending side of the teaching channel. It keeps
// the current chain key and the next index, and remembers every sealed frame
// so that a retry of the same logical message returns the exact saved
// ciphertext instead of producing a new one.
type Sender struct {
	channelID []byte
	chainKey  []byte
	nextIndex uint64
	// saved maps a logical message id to its sealed frame bytes.
	saved map[string][]byte
	// indexOf maps a logical message id to the index it was assigned.
	indexOf map[string]uint64
}

// NewSender creates a sender bound to a channel id and root key.
func NewSender(channelID, rootKey []byte) (*Sender, error) {
	if len(rootKey) != KeySize {
		return nil, ErrBadRootKey
	}
	if len(channelID) != ChannelIDSize {
		return nil, ErrBadChannelID
	}
	return &Sender{
		channelID: append([]byte(nil), channelID...),
		chainKey:  append([]byte(nil), rootKey...),
		saved:     map[string][]byte{},
		indexOf:   map[string]uint64{},
	}, nil
}

// NextIndex reports the index the next new logical message will receive.
func (s *Sender) NextIndex() uint64 { return s.nextIndex }

// SavedCount reports how many logical messages have sealed frames stored.
func (s *Sender) SavedCount() int { return len(s.saved) }

// Seal assigns a fresh index to a new logical message id and seals it.
//
// A message id may only be sealed once with one payload: reusing an id with a
// different payload is rejected so an index can never carry two plaintexts.
// Retries must go through Retry, which returns the original ciphertext.
func (s *Sender) Seal(messageID string, plaintext []byte) (raw []byte, index uint64, err error) {
	if old, ok := s.saved[messageID]; ok {
		// Reusing an id (and therefore its index) for a different payload is
		// explicitly forbidden; the demo surfaces this as an error rather
		// than silently re-keying an old index.
		return nil, 0, &RetryMismatchError{MessageID: messageID, Saved: append([]byte(nil), old...)}
	}
	index = s.nextIndex
	msgKey := DeriveMessageKey(s.chainKey)
	sealed, err := Seal(msgKey, EncodeAAD(s.channelID, index), plaintext)
	if err != nil {
		return nil, 0, err
	}
	raw = MarshalFrame(s.channelID, index, sealed)
	s.saved[messageID] = append([]byte(nil), raw...)
	s.indexOf[messageID] = index
	s.chainKey = DeriveNextChainKey(s.chainKey)
	s.nextIndex++
	return raw, index, nil
}

// Retry returns the exact frame already saved for a logical message. The
// receiver will accept the original ciphertext again as long as its skipped
// key has not been consumed; after consumption it is correctly reported as a
// duplicate. No new index is ever allocated on retry.
func (s *Sender) Retry(messageID string) ([]byte, error) {
	raw, ok := s.saved[messageID]
	if !ok {
		return nil, ErrUnknownMessage
	}
	return append([]byte(nil), raw...), nil
}

// IndexOf reports the index assigned to a sealed logical message.
func (s *Sender) IndexOf(messageID string) (uint64, bool) {
	idx, ok := s.indexOf[messageID]
	return idx, ok
}

// RetryMismatchError indicates a caller tried to seal an already-used logical
// message id (which already owns an index) with different content.
type RetryMismatchError struct {
	MessageID string
	Saved     []byte
}

func (e *RetryMismatchError) Error() string {
	return "chain: logical message already sealed at an index; use Retry for the saved ciphertext instead of reusing the index"
}
