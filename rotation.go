package sessions

import (
	"errors"
	"net/http"
	"time"
)

var errKeyLength = errors.New("sessions: every key must be exactly 32 bytes")

// keyGeneration is an immutable published set of keys. The primary key (index
// 0) is used to seal new cookies; the remaining keys are accepted when reading.
type keyGeneration struct {
	keys [][32]byte
}

type groupKey struct {
	cookie string
	gen    *keyGeneration
}

// authGroup shares the plaintext produced by a single Open call between
// requests that carry exactly the same cookie and joined the same read
// generation. It is released when the last member finishes Enable.
type authGroup struct {
	done  chan struct{}
	plain []byte
	hit   int
	err   error
	users int

	// authFailed is set when authentication produced an application error
	// (rather than an invalid token). A group that failed must not absorb new
	// members, so the next request retries instead of reusing the failure.
	authFailed bool

	sealRound *sealRound
}

// sealRound shares one Seal result between read-only requests that choose the
// same write generation while they belong to the same auth group.
type sealRound struct {
	done  chan struct{}
	gen   *keyGeneration
	token string
	err   error
}

// readContext records how the cache for a read-only request was obtained so
// that the response can decide whether the cookie must be reissued.
type readContext struct {
	gen    *keyGeneration
	hit    int // index of the key that opened the cookie; -1 when there was none
	cookie string
}

type publishSnapshot struct {
	gen   *keyGeneration
	codec TokenCodec
}

// publish returns the currently published generation together with the codec.
func (s *Session) publish() *publishSnapshot {
	s.keysMu.Lock()
	defer s.keysMu.Unlock()

	if s.keys == nil {
		s.keys = &keyGeneration{keys: make([][32]byte, 1)}
	}
	codec := s.Codec
	if codec == nil {
		codec = SecretboxCodec{}
	}
	return &publishSnapshot{gen: s.keys, codec: codec}
}

// RotateKeys atomically publishes a new key generation. primary becomes the
// key used to seal new cookies; oldKeys remain valid for reading. Every key
// must be exactly 32 bytes. If any key is invalid the published state is left
// unchanged.
//
// All inputs are copied, so the caller may reuse or modify the slices after
// RotateKeys returns. In-flight requests continue using the generation they
// captured when they entered Enable. RotateKeys does not wait for blocked
// authentication or sealing work.
func (s *Session) RotateKeys(primary []byte, oldKeys ...[]byte) error {
	if len(primary) != 32 {
		return errKeyLength
	}
	for _, key := range oldKeys {
		if len(key) != 32 {
			return errKeyLength
		}
	}

	keys := make([][32]byte, 1+len(oldKeys))
	copy(keys[0][:], primary)
	for i, key := range oldKeys {
		copy(keys[i+1][:], key)
	}

	s.keysMu.Lock()
	s.keys = &keyGeneration{keys: keys}
	s.keysMu.Unlock()
	return nil
}

func cloneKeys(keys [][32]byte) [][32]byte {
	out := make([][32]byte, len(keys))
	copy(out, keys)
	return out
}

func clonePlain(plain []byte) []byte {
	if plain == nil {
		return nil
	}
	out := make([]byte, len(plain))
	copy(out, plain)
	return out
}

// joinGroup registers the request as a member of the auth group for the
// supplied cookie and generation. It reports whether the caller must perform
// the authentication itself. A group that previously failed authentication is
// never joined again; the caller starts a fresh group instead.
func (s *Session) joinGroup(key groupKey) (*authGroup, bool) {
	s.groupsMu.Lock()
	defer s.groupsMu.Unlock()

	g := s.groups[key]
	if g != nil && g.authFailed {
		if g.users <= 0 {
			delete(s.groups, key)
		}
		g = nil
	}
	leader := false
	if g == nil {
		g = &authGroup{done: make(chan struct{})}
		if s.groups == nil {
			s.groups = make(map[groupKey]*authGroup)
		}
		s.groups[key] = g
		leader = true
	}
	g.users++
	return g, leader
}

// leaveGroup releases one member. When the last member leaves, the record and
// its plaintext are dropped so the next request with the same cookie
// authenticates again.
func (s *Session) leaveGroup(key groupKey, g *authGroup) {
	if g == nil {
		return
	}

	s.groupsMu.Lock()
	defer s.groupsMu.Unlock()

	g.users--
	if g.users <= 0 {
		if cur := s.groups[key]; cur == g {
			delete(s.groups, key)
		}
		g.plain = nil
		if g.authFailed {
			g.users = 0
		}
	}
}

// loadGrouped loads a cache for cookie, sharing the authentication plaintext
// with other requests in the same group. Each request unmarshals the shared
// plaintext into its own cache, so maps and values such as []byte are never
// shared between requests.
func (s *Session) loadGrouped(cookie string, snap *publishSnapshot) (*cache, *groupContext, error) {
	key := groupKey{cookie: cookie, gen: snap.gen}
	g, leader := s.joinGroup(key)

	rc := &readContext{gen: snap.gen, hit: -1, cookie: cookie}

	if leader {
		plain, hit, err := snap.codec.Open(cookie, cloneKeys(snap.gen.keys))
		s.groupsMu.Lock()
		g.plain, g.hit, g.err = clonePlain(plain), hit, err
		close(g.done)
		s.groupsMu.Unlock()
	} else {
		<-g.done
	}

	s.groupsMu.Lock()
	plain, hit, authErr := g.plain, g.hit, g.err
	s.groupsMu.Unlock()

	if authErr != nil {
		if isInvalidToken(authErr) {
			// Unknown, corrupt or expired tokens produce an empty session. The
			// empty result is valid to share with the current members only.
			return newCache(s.Lifetime), &groupContext{read: rc, group: g, key: key}, nil
		}
		// An application error may not be cached: remove the group so the
		// next request with this cookie authenticates again.
		s.groupsMu.Lock()
		if cur := s.groups[key]; cur == g {
			delete(s.groups, key)
		}
		g.authFailed = true
		s.groupsMu.Unlock()
		s.leaveGroup(key, g)
		return nil, nil, authErr
	}

	c := &cache{}
	if err := c.unmarshal(plain); err != nil {
		s.leaveGroup(key, g)
		return nil, nil, err
	}
	if time.Now().After(c.Expiry) {
		rc.hit = -1
		return newCache(s.Lifetime), &groupContext{read: rc, group: g, key: key}, nil
	}

	rc.hit = hit
	return c, &groupContext{read: rc, group: g, key: key}, nil
}

func isInvalidToken(err error) bool {
	return errors.Is(err, errInvalidToken)
}

// sharedSeal returns a token for plain under the generation in snap, sharing
// one Seal result with read-only requests in the same auth group that also use
// snap's generation. It never blocks RotateKeys.
func (s *Session) sharedSeal(g *authGroup, key groupKey, snap *publishSnapshot, plain []byte) (string, error) {
	s.groupsMu.Lock()
	if g == nil || s.groups[key] != g {
		s.groupsMu.Unlock()
		return snap.codec.Seal(clonePlain(plain), snap.gen.keys[0])
	}

	round := g.sealRound
	leader := false
	if round == nil || round.gen != snap.gen {
		round = &sealRound{done: make(chan struct{}), gen: snap.gen}
		g.sealRound = round
		leader = true
	}
	s.groupsMu.Unlock()

	if leader {
		token, err := snap.codec.Seal(clonePlain(plain), snap.gen.keys[0])
		s.groupsMu.Lock()
		round.token, round.err = token, err
		close(round.done)
		s.groupsMu.Unlock()
		return token, err
	}

	<-round.done
	s.groupsMu.Lock()
	token, err := round.token, round.err
	s.groupsMu.Unlock()
	return token, err
}

// registerCookie registers a Set-Cookie header for token, but only if gen is
// still the published generation at the moment of registration. If it is not,
// the cookie is not written and the caller must seal again against the newer
// generation.
func (s *Session) registerCookie(w http.ResponseWriter, gen *keyGeneration, expiry time.Time, token string) (bool, error) {
	s.keysMu.Lock()
	defer s.keysMu.Unlock()

	if s.keys != gen {
		return false, nil
	}

	cookie := &http.Cookie{
		Name:     cookieName,
		Value:    token,
		Path:     s.Path,
		Domain:   s.Domain,
		Secure:   s.Secure,
		HttpOnly: s.HttpOnly,
		SameSite: s.SameSite,
	}
	if s.Persist {
		cookie.Expires = time.Unix(expiry.Unix()+1, 0)        // Round up to the nearest second.
		cookie.MaxAge = int(time.Until(expiry).Seconds() + 1) // Round up to the nearest second.
	}

	if len(cookie.String()) > 4096 {
		return false, ErrCookieTooLong
	}
	w.Header().Add("Vary", "Cookie")
	http.SetCookie(w, cookie)

	return true, nil
}

func (s *Session) deleteCookie(w http.ResponseWriter) {
	http.SetCookie(w, &http.Cookie{
		Name:     cookieName,
		Value:    "",
		Path:     s.Path,
		Domain:   s.Domain,
		Secure:   s.Secure,
		HttpOnly: s.HttpOnly,
		SameSite: s.SameSite,
		Expires:  time.Unix(1, 0),
		MaxAge:   -1,
	})
}
