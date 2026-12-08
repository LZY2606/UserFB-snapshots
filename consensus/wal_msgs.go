package consensus

import (
	"encoding/binary"
	"errors"
	"fmt"
	"time"
)

// msgInfo is a consensus message (proposal, block part, vote) together with
// the peer it came from. An empty PeerID means the message was produced by
// this node itself.
type msgInfo struct {
	Msg    []byte `json:"msg"`
	PeerID string `json:"peer_key"`
}

// RoundStepType enumerates the state of the consensus state machine.
type RoundStepType uint8

// timeoutInfo is a scheduled consensus timeout.
type timeoutInfo struct {
	Duration time.Duration `json:"duration"`
	Height   int64         `json:"height"`
	Round    int32         `json:"round"`
	Step     RoundStepType `json:"step"`
}

func (ti *timeoutInfo) String() string {
	return fmt.Sprintf("%v ; %d/%d %v", ti.Duration, ti.Height, ti.Round, ti.Step)
}

const (
	walTagEndHeight byte = 1
	walTagMsgInfo   byte = 2
	walTagTimeout   byte = 3
)

// marshalTimedWALMessage serialises a TimedWALMessage into the record body
// stored inside a WAL frame.
//
// Layout: 8 bytes unix-nano time | 1 byte tag | tag specific payload.
func marshalTimedWALMessage(dst []byte, v *TimedWALMessage) ([]byte, error) {
	dst = binary.BigEndian.AppendUint64(dst, uint64(v.Time.UnixNano()))
	switch m := v.Msg.(type) {
	case EndHeightMessage:
		dst = append(dst, walTagEndHeight)
		dst = binary.AppendVarint(dst, m.Height)
	case msgInfo:
		dst = append(dst, walTagMsgInfo)
		dst = binary.AppendUvarint(dst, uint64(len(m.PeerID)))
		dst = append(dst, m.PeerID...)
		dst = append(dst, m.Msg...)
	case timeoutInfo:
		dst = append(dst, walTagTimeout)
		dst = binary.AppendVarint(dst, int64(m.Duration))
		dst = binary.AppendVarint(dst, m.Height)
		dst = binary.AppendVarint(dst, int64(m.Round))
		dst = append(dst, byte(m.Step))
	default:
		return nil, fmt.Errorf("to proto: wal message not recognized: %T", m)
	}
	return dst, nil
}

var errShortWALMessage = errors.New("short wal message")

func unmarshalTimedWALMessage(data []byte) (*TimedWALMessage, error) {
	if len(data) < 9 {
		return nil, errShortWALMessage
	}
	ts := time.Unix(0, int64(binary.BigEndian.Uint64(data[:8]))).UTC()
	tag, rest := data[8], data[9:]
	readVarint := func() (int64, error) {
		v, n := binary.Varint(rest)
		if n <= 0 {
			return 0, errShortWALMessage
		}
		rest = rest[n:]
		return v, nil
	}
	switch tag {
	case walTagEndHeight:
		h, err := readVarint()
		if err != nil {
			return nil, err
		}
		return &TimedWALMessage{Time: ts, Msg: EndHeightMessage{Height: h}}, nil
	case walTagMsgInfo:
		l, n := binary.Uvarint(rest)
		if n <= 0 || uint64(len(rest)-n) < l {
			return nil, errShortWALMessage
		}
		rest = rest[n:]
		peer := string(rest[:l])
		msg := append([]byte(nil), rest[l:]...)
		return &TimedWALMessage{Time: ts, Msg: msgInfo{Msg: msg, PeerID: peer}}, nil
	case walTagTimeout:
		d, err := readVarint()
		if err != nil {
			return nil, err
		}
		h, err := readVarint()
		if err != nil {
			return nil, err
		}
		r, err := readVarint()
		if err != nil {
			return nil, err
		}
		if len(rest) < 1 {
			return nil, errShortWALMessage
		}
		return &TimedWALMessage{Time: ts, Msg: timeoutInfo{
			Duration: time.Duration(d), Height: h, Round: int32(r), Step: RoundStepType(rest[0]),
		}}, nil
	default:
		return nil, fmt.Errorf("from proto: wal message not recognized: tag %d", tag)
	}
}
