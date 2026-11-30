package nosurf

import (
	"crypto/hmac"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"errors"
	"net/http"
)

// MinSessionBindingKeyLength is the minimum acceptable length
// of the key passed to SetSessionBinding.
const MinSessionBindingKeyLength = 32

// bindingTagLength is the length of the HMAC tag that binds
// a CSRF cookie to a particular session state.
const bindingTagLength = sha256.Size

// errors returned by SetSessionBinding
var (
	ErrBindingKeyTooShort = errors.New("nosurf: session binding key must be at least 32 bytes long")
	ErrBindingLookupNil   = errors.New("nosurf: session binding lookup function must not be nil")
)

// sessionBinding ties CSRF tokens to an application-provided
// session identifier and its generation.
type sessionBinding struct {
	// The key used to authenticate the binding tag.
	// It is copied on SetSessionBinding and held
	// independently of the caller's slice.
	key []byte
	// Returns the stable session identifier and its
	// generation for the current request.
	lookup func(*http.Request) (sessionID string, generation uint64)
}

// SetSessionBinding makes the handler bind its CSRF tokens to the
// session state the application reports through lookup.
//
// lookup is called with the request being processed and must return
// the stable identifier of the current session and its generation.
// Applications are expected to bump the generation whenever the
// authorization state changes (login, logout, workspace switch, ...).
//
// Once enabled, the token cookie carries an authentication tag over
// the token, the session identifier and the generation, so both the
// cookie and the form tokens accepted by the middleware belong only
// to that exact session state. The cookie never contains the session
// identifier in a readable form. The key must be at least
// MinSessionBindingKeyLength bytes long and is copied, so the caller
// may reuse or mutate its slice afterwards.
//
// The handler evaluates lookup once per request while verifying;
// RegenerateToken re-reads it, so a token regenerated after the
// application changed the session state within the same request is
// bound to the fresh state.
//
// Calling SetSessionBinding is optional; if it is never called,
// the handler keeps its historical cookie and Origin behavior.
func (h *CSRFHandler) SetSessionBinding(key []byte, lookup func(*http.Request) (sessionID string, generation uint64)) error {
	if lookup == nil {
		return ErrBindingLookupNil
	}
	if len(key) < MinSessionBindingKeyLength {
		return ErrBindingKeyTooShort
	}

	k := make([]byte, len(key))
	copy(k, key)

	h.binding = &sessionBinding{key: k, lookup: lookup}
	return nil
}

// tag computes the authentication tag binding the given token
// to the given session state.
func (b *sessionBinding) tag(token []byte, sessionID string, generation uint64) []byte {
	mac := hmac.New(sha256.New, b.key)
	mac.Write([]byte("nosurf session binding"))

	var buf [8]byte
	binary.BigEndian.PutUint64(buf[:], uint64(len(sessionID)))
	mac.Write(buf[:])
	mac.Write([]byte(sessionID))

	binary.BigEndian.PutUint64(buf[:], generation)
	mac.Write(buf[:])

	mac.Write(token)

	return mac.Sum(nil)
}

// seal returns the cookie value for the given token
// bound to the given session state.
func (b *sessionBinding) seal(token []byte, sessionID string, generation uint64) []byte {
	value := make([]byte, 0, tokenLength+bindingTagLength)
	value = append(value, token...)
	value = append(value, b.tag(token, sessionID, generation)...)
	return value
}

// open verifies a cookie value against the given session state
// and returns the real token it carries. It returns nil if the
// value is malformed or doesn't belong to this session state.
func (b *sessionBinding) open(value []byte, sessionID string, generation uint64) []byte {
	if len(value) != tokenLength+bindingTagLength {
		return nil
	}

	token := value[:tokenLength]
	tag := value[tokenLength:]
	if subtle.ConstantTimeCompare(tag, b.tag(token, sessionID, generation)) != 1 {
		return nil
	}

	realToken := make([]byte, tokenLength)
	copy(realToken, token)
	return realToken
}
