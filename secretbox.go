package sessions

import (
	"crypto/rand"
	"encoding/base64"
	"errors"

	"golang.org/x/crypto/nacl/secretbox"
)

var errInvalidToken = errors.New("session: invalid token")

// TokenCodec is the cryptographic boundary used by the session middleware.
//
// Open authenticates and decrypts a session token using the supplied key ring
// (keys[0] is the primary key of the read snapshot) and returns the plaintext
// (the gob-encoded cache bytes) together with the index of the key that
// successfully opened the token.
//
// Seal encrypts plaintext with exactly one key and returns the serialized
// token. Implementations must be safe for concurrent use.
type TokenCodec interface {
	Open(token string, keys [][32]byte) ([]byte, int, error)
	Seal(plain []byte, key [32]byte) (string, error)
}

// SecretboxCodec is the default TokenCodec. It keeps the original
// nacl/secretbox token format: a 24-byte random nonce prefixed to the
// secretbox sealed box, encoded with RawURLEncoding base64. Cookies issued by
// older versions of this package can therefore still be read directly.
type SecretboxCodec struct{}

// Open decodes and authenticates token against keys in order. It returns
// errInvalidToken (wrapped through the package sentinel identity) when the
// token is malformed or none of the keys authenticates it.
func (SecretboxCodec) Open(token string, keys [][32]byte) ([]byte, int, error) {
	box, err := base64.RawURLEncoding.DecodeString(token)
	if err != nil {
		return nil, -1, errInvalidToken
	}

	if len(box) < 24 {
		return nil, -1, errInvalidToken
	}
	var nonce [24]byte
	copy(nonce[:], box[:24])

	for i := range keys {
		key := keys[i] // copy the array value; the codec never aliases the ring
		out, ok := secretbox.Open(nil, box[24:], &nonce, &key)
		if ok {
			return out, i, nil
		}
	}

	return nil, -1, errInvalidToken
}

// Seal encrypts plain with a fresh random nonce under key.
func (SecretboxCodec) Seal(plain []byte, key [32]byte) (string, error) {
	var nonce [24]byte
	_, err := rand.Read(nonce[:])
	if err != nil {
		return "", err
	}

	box := secretbox.Seal(nonce[:], plain, &nonce, &key)

	return base64.RawURLEncoding.EncodeToString(box), nil
}

func encrypt(in []byte, key [32]byte) (string, error) {
	return SecretboxCodec{}.Seal(in, key)
}

func decrypt(token string, keys [][32]byte) ([]byte, error) {
	out, _, err := SecretboxCodec{}.Open(token, keys)
	return out, err
}
