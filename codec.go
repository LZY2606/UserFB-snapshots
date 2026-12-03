package scs

import (
	"bytes"
	"encoding/gob"
	"time"
)

// Codec is the interface for encoding/decoding session data to and from a byte
// slice for use by the session store.
type Codec interface {
	Encode(deadline time.Time, values map[string]interface{}) ([]byte, error)
	Decode([]byte) (deadline time.Time, values map[string]interface{}, err error)
}

// KeyExpiryCodec is an optional extension to Codec implemented by codecs that
// can persist the independent expiry times of individual session keys (set
// with SessionManager.PutWithExpiry) alongside the session values.
//
// The expiry map is keyed by the same application-supplied key strings as
// values, but it is encoded as a separate payload field. Consequently any
// arbitrary string key -- including one that happens to be named like an
// internal field -- can be stored in values without colliding with the
// expiry metadata.
//
// GobCodec implements this interface. Custom codecs that only implement
// Codec continue to work, but per-key expiry metadata will not be persisted
// by them.
type KeyExpiryCodec interface {
	Codec

	// EncodeWithKeyExpiry encodes the session deadline, values and the
	// absolute expiry time of any keys with an independent expiry. A nil
	// keyExpiries map means that no keys have independent expiry.
	EncodeWithKeyExpiry(deadline time.Time, values map[string]interface{}, keyExpiries map[string]time.Time) ([]byte, error)

	// DecodeWithKeyExpiry decodes a payload produced by
	// EncodeWithKeyExpiry. Payloads written by older versions of the codec
	// (without expiry metadata) decode successfully with a nil or empty
	// keyExpiries map.
	DecodeWithKeyExpiry(b []byte) (deadline time.Time, values map[string]interface{}, keyExpiries map[string]time.Time, err error)
}

// GobCodec is used for encoding/decoding session data to and from a byte
// slice using the encoding/gob package.
type GobCodec struct{}

// gobSession is the on-wire representation of a session. KeyExpiries is a
// separate field rather than a reserved key inside Values, so application
// keys share no namespace with the metadata.
type gobSession struct {
	Deadline    time.Time
	Values      map[string]interface{}
	KeyExpiries map[string]time.Time
}

// Encode converts a session deadline and values into a byte slice.
func (GobCodec) Encode(deadline time.Time, values map[string]interface{}) ([]byte, error) {
	return GobCodec{}.EncodeWithKeyExpiry(deadline, values, nil)
}

// EncodeWithKeyExpiry converts a session deadline, values and per-key expiry
// times into a byte slice.
func (GobCodec) EncodeWithKeyExpiry(deadline time.Time, values map[string]interface{}, keyExpiries map[string]time.Time) ([]byte, error) {
	aux := &gobSession{
		Deadline:    deadline,
		Values:      values,
		KeyExpiries: keyExpiries,
	}

	var b bytes.Buffer
	if err := gob.NewEncoder(&b).Encode(aux); err != nil {
		return nil, err
	}

	return b.Bytes(), nil
}

// Decode converts a byte slice into a session deadline and values.
func (GobCodec) Decode(b []byte) (time.Time, map[string]interface{}, error) {
	deadline, values, _, err := GobCodec{}.DecodeWithKeyExpiry(b)
	return deadline, values, err
}

// DecodeWithKeyExpiry converts a byte slice into a session deadline, values
// and per-key expiry times. Payloads encoded before per-key expiry support
// existed are decoded with a nil keyExpiries map.
func (GobCodec) DecodeWithKeyExpiry(b []byte) (time.Time, map[string]interface{}, map[string]time.Time, error) {
	aux := &gobSession{}

	r := bytes.NewReader(b)
	if err := gob.NewDecoder(r).Decode(aux); err != nil {
		return time.Time{}, nil, nil, err
	}

	return aux.Deadline, aux.Values, aux.KeyExpiries, nil
}
