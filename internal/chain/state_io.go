package chain

import (
	"encoding/hex"
	"errors"
)

// ErrBadSnapshot is returned when a persisted snapshot cannot be applied.
var ErrBadSnapshot = errors.New("chain: malformed persisted snapshot")

// Export serializes the receiver state as hex-encoded key material suitable
// for the JSON store. Key bytes never leave the process in plaintext logs;
// the UI only displays counts and digests.
func (s *State) Export() (channelIDHex, chainKeyHex string, nextIndex uint64, skipped []StoredSkipped) {
	skipped = make([]StoredSkipped, 0, len(s.skipped))
	for _, k := range s.skipped {
		skipped = append(skipped, StoredSkipped{Index: k.index, MsgKeyHex: hex.EncodeToString(k.msgKey)})
	}
	return hex.EncodeToString(s.channelID), hex.EncodeToString(s.chainKey), s.nextIndex, skipped
}

// StoredSkipped is the serializable form of a buffered skipped key.
type StoredSkipped struct {
	Index     uint64
	MsgKeyHex string
}

// Import rebuilds a State from persisted fields.
func Import(channelIDHex, chainKeyHex string, nextIndex uint64, skipped []StoredSkipped) (*State, error) {
	channelID, err := hex.DecodeString(channelIDHex)
	if err != nil || len(channelID) != ChannelIDSize {
		return nil, ErrBadSnapshot
	}
	chainKey, err := hex.DecodeString(chainKeyHex)
	if err != nil || len(chainKey) != KeySize {
		return nil, ErrBadSnapshot
	}
	st := &State{
		channelID: channelID,
		chainKey:  chainKey,
		nextIndex: nextIndex,
	}
	for _, e := range skipped {
		key, err := hex.DecodeString(e.MsgKeyHex)
		if err != nil || len(key) != KeySize {
			return nil, ErrBadSnapshot
		}
		if e.Index >= nextIndex {
			return nil, ErrBadSnapshot
		}
		st.skipped = append(st.skipped, skippedKey{index: e.Index, msgKey: key})
	}
	return st, nil
}
