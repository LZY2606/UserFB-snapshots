package sessions

import (
	"crypto/rand"
	"encoding/base64"
	"errors"

	"golang.org/x/crypto/nacl/secretbox"
)

var errInvalidToken = errors.New("session: invalid token")

// TokenCodec seals and opens session tokens. Implementations must be safe for
// concurrent use.
//
// Open authenticates token against keys and returns the recovered plaintext
// together with the index of the key that authenticated it. A token that cannot
// be authenticated must be reported using an error that wraps errInvalidToken
// (the default implementation returns it directly) so that it is treated as an
// anonymous session rather than an application error.
//
// Seal encrypts and authenticates plain using key and returns the token.
//
// Neither plaintext nor the keys passed to a codec may alias mutable state
// owned by the session middleware; the middleware always supplies fresh copies.
type TokenCodec interface {
	Open(token string, keys [][32]byte) ([]byte, int, error)
	Seal(plain []byte, key [32]byte) (string, error)
}

// SecretboxCodec is the default TokenCodec. It uses the original nacl/secretbox
// token format: a random 24-byte nonce followed by the secretbox ciphertext,
// encoded with base64 Raw URL encoding. Cookies written by older versions of
// this package can therefore still be opened.
type SecretboxCodec struct{}

// Open implements TokenCodec.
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
		out, ok := secretbox.Open(nil, box[24:], &nonce, &keys[i])
		if ok {
			return out, i, nil
		}
	}

	return nil, -1, errInvalidToken
}

// Seal implements TokenCodec.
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
