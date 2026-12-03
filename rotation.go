package sessions

import (
	"context"
	"errors"
	"fmt"
	"net/http"
	"sync"
	"time"
)

// keyGeneration is an immutable, complete snapshot of the key ring published
// by one successful RotateKeys call (or by New). keys[0] is always the
// primary key used for newly written cookies; the remaining entries are old
// keys kept for reading cookies issued by earlier generations.
type keyGeneration struct {
	id   uint64
	keys [][32]byte
}

// groupKey identifies the only axis on which read-only authentication work
// is shared: one Session instance (the registry itself), one read generation
// snapshot and one exact session cookie value.
type groupKey struct {
	genID  uint64
	cookie string
}

// sealJob coordinates a single shared encryption of the group plaintext for
// one write generation. The leader runs the codec; every other member waits
// for the result.
type sealJob struct {
	done  chan struct{}
	token string
	err   error
}

// readGroup is the shared authentication record for a (generation, cookie)
// pair. It lives in Session.groups until the last member request completes
// Enable. The plaintext and hit index produced by the single shared Open are
// treated as read-only by every member; each member decodes its own cache.
type readGroup struct {
	key   groupKey
	gen   *keyGeneration
	codec TokenCodec

	authDone chan struct{}
	plain    []byte
	hit      int
	authErr  error

	mu   sync.Mutex
	refs int

	// seals caches one shared Seal per write generation id.
	seals map[uint64]*sealJob
}

func newReadGroup(key groupKey, gen *keyGeneration, codec TokenCodec) *readGroup {
	return &readGroup{
		key:      key,
		gen:      gen,
		codec:    codec,
		authDone: make(chan struct{}),
		seals:    make(map[uint64]*sealJob),
	}
}

func (g *readGroup) finishAuth(plain []byte, hit int, err error) {
	g.plain = plain
	g.hit = hit
	g.authErr = err
	close(g.authDone)
}

// sharedSeal returns the group's single encrypted cookie value for write
// generation wg. Concurrent members in the same generation coalesce onto one
// codec.Seal call. A rotation that advances the write generation produces a
// different job and a fresh seal; stale tokens are never registered.
func (g *readGroup) sharedSeal(wg *keyGeneration) (string, error) {
	g.mu.Lock()
	job, ok := g.seals[wg.id]
	if !ok {
		job = &sealJob{done: make(chan struct{})}
		g.seals[wg.id] = job
		g.mu.Unlock()

		// Copy the plaintext so a codec wrapper cannot alias or mutate the
		// shared read-only authentication bytes.
		plainCopy := append([]byte(nil), g.plain...)
		token, err := g.codec.Seal(plainCopy, wg.keys[0])
		job.token = token
		job.err = err
		close(job.done)
		return token, err
	}
	g.mu.Unlock()

	<-job.done
	return job.token, job.err
}

// requestScope is stored in the request context by the outermost Enable for a
// Session. Nested Enable calls on the same Session reuse it and do not join
// a second group or run a second commit.
type requestScope struct {
	session       *Session
	cache         *cache
	group         *readGroup
	readGen       *keyGeneration
	rekeyEligible bool
}

type scopeContextKey string

var contextKeyScope scopeContextKey = "session-scope"

func addScopeToContext(r *http.Request, sc *requestScope) *http.Request {
	ctx := context.WithValue(r.Context(), contextKeyScope, sc)
	return r.WithContext(ctx)
}

func scopeFromContext(r *http.Request) (*requestScope, bool) {
	sc, ok := r.Context().Value(contextKeyScope).(*requestScope)
	return sc, ok
}

// RotateKeys publishes a new key generation without stopping service.
//
// primary is the key used to seal every cookie written after the call;
// oldKeys are retained only so cookies issued by earlier generations remain
// readable. Every key must be exactly 32 bytes. Validation happens before any
// published state changes, so a failed call leaves the current generation
// untouched. All key bytes are copied at publication time; mutating the
// caller's slices after the call returns has no effect on the Session.
//
// A successful call allocates a new generation id. Requests already inside
// Enable keep using the complete snapshot they took at entry; requests
// entering afterwards authenticate against the new snapshot and never reuse
// an older generation's authentication result. RotateKeys only swaps the
// immutable snapshot and never waits for in-flight authentication or
// encryption tasks.
func (s *Session) RotateKeys(primary []byte, oldKeys ...[]byte) error {
	if len(primary) != 32 {
		return fmt.Errorf("session: primary key must be exactly 32 bytes, got %d", len(primary))
	}
	for i, old := range oldKeys {
		if len(old) != 32 {
			return fmt.Errorf("session: old key %d must be exactly 32 bytes, got %d", i, len(old))
		}
	}

	keys := make([][32]byte, 0, 1+len(oldKeys))
	var primaryKey [32]byte
	copy(primaryKey[:], primary)
	keys = append(keys, primaryKey)
	for _, old := range oldKeys {
		var oldKey [32]byte
		copy(oldKey[:], old)
		keys = append(keys, oldKey)
	}

	s.genMu.Lock()
	s.genID++
	gen := &keyGeneration{id: s.genID, keys: keys}
	s.currentGen = gen
	s.genMu.Unlock()

	return nil
}

func (s *Session) snapshotGeneration() *keyGeneration {
	s.genMu.RLock()
	gen := s.currentGen
	s.genMu.RUnlock()
	return gen
}

func (s *Session) codecOrDefault() TokenCodec {
	if s.Codec != nil {
		return s.Codec
	}
	return SecretboxCodec{}
}

// cloneKeys returns a private copy of a generation's key ring so codec calls
// never receive a slice aliasing internal generation storage.
func cloneKeys(keys [][32]byte) [][32]byte {
	return append(make([][32]byte, 0, len(keys)), keys...)
}

func keysEqual(a, b [32]byte) bool {
	return a == b
}

func isInvalidTokenError(err error) bool {
	return errors.Is(err, errInvalidToken)
}

// loadShared performs cookie loading and, for a valid session cookie, joins
// (or creates) the shared read group for this generation and cookie. The
// returned cache is always the request's own decoded cache; the group only
// shares the authenticated plaintext and hit key position.
func (s *Session) loadShared(r *http.Request, gen *keyGeneration, codec TokenCodec) (*cache, *readGroup, bool, error) {
	cookie, err := r.Cookie(cookieName)
	if err == http.ErrNoCookie {
		return newCache(s.Lifetime), nil, false, nil
	} else if err != nil {
		return nil, nil, false, err
	}
	token := cookie.Value

	key := groupKey{genID: gen.id, cookie: token}

	s.groupMu.Lock()
	g := s.groups[key]
	if g == nil {
		g = newReadGroup(key, gen, codec)
		g.refs = 1
		s.groups[key] = g
		s.groupMu.Unlock()

		// The leader runs the shared authentication. Registry locks are not
		// held across the codec call, so a blocked or slow codec cannot block
		// RotateKeys or any other group.
		plain, hit, openErr := codec.Open(token, cloneKeys(gen.keys))
		g.finishAuth(plain, hit, openErr)
	} else {
		g.mu.Lock()
		g.refs++
		g.mu.Unlock()
		s.groupMu.Unlock()

		<-g.authDone
	}

	if g.authErr != nil {
		if isInvalidTokenError(g.authErr) {
			// Unknown, malformed or unauthenticable cookies keep the historic
			// rule: an empty session, and the business handler still runs.
			return newCache(s.Lifetime), g, false, nil
		}
		// Other codec failures are delivered to this request's ErrorHandler
		// only. The group record is released with its members; the failure
		// is never cached beyond the group lifetime.
		return nil, g, false, g.authErr
	}

	c := &cache{}
	if decodeErr := c.decodeBytes(g.plain); decodeErr != nil {
		return nil, g, false, decodeErr
	}

	if time.Now().After(c.Expiry) {
		// Expired cookies likewise resolve to a fresh empty session.
		return newCache(s.Lifetime), g, false, nil
	}

	return c, g, true, nil
}

// releaseGroup drops this request's membership and removes the registry
// record once the last member has completed Enable. A later request with the
// same cookie then creates a fresh group and re-authenticates.
func (s *Session) releaseGroup(g *readGroup) {
	s.groupMu.Lock()
	g.mu.Lock()
	g.refs--
	if g.refs <= 0 {
		delete(s.groups, g.key)
	}
	g.mu.Unlock()
	s.groupMu.Unlock()
}

// commit performs the single save/commit for the outermost Enable request.
func (s *Session) commit(w http.ResponseWriter, c *cache, sc *requestScope, codec TokenCodec) error {
	c.mu.Lock()
	modified := c.modified
	destroyed := c.destroyed
	expiry := c.Expiry
	c.mu.Unlock()

	if destroyed {
		http.SetCookie(w, s.destroyCookie())
		return nil
	}

	if modified {
		// Business mutations always encode this request's own cache; the
		// shared read ciphertext is never used for writes.
		return s.commitModified(w, c, expiry, codec)
	}

	if sc != nil && sc.rekeyEligible && sc.group != nil {
		return s.commitReadOnlyRekey(w, c, sc, codec)
	}

	// Anonymous empty sessions and invalid/expired cookies send no cookie,
	// matching the original middleware behaviour.
	return nil
}

// commitModified encodes the request's own cache against the generation that
// is current at the registration point. If a rotation publishes a new
// generation while encoding is in flight, the stale token is discarded and
// the value is re-encoded against the newest primary.
func (s *Session) commitModified(w http.ResponseWriter, c *cache, expiry time.Time, codec TokenCodec) error {
	for {
		writeGen := s.snapshotGeneration()

		token, err := c.encode(codec, writeGen.keys[0])
		if err != nil {
			return err
		}

		if s.snapshotGeneration().id != writeGen.id {
			continue
		}

		cookie := s.sessionCookie(token, expiry)
		if len(cookie.String()) > 4096 {
			return ErrCookieTooLong
		}
		w.Header().Add("Vary", "Cookie")
		http.SetCookie(w, cookie)
		return nil
	}
}

// commitReadOnlyRekey reissues a cookie for an unmodified read group when the
// key that authenticated the request is not the primary key of the generation
// current at Set-Cookie registration. The original gob plaintext (and thus
// Data and the absolute Expiry) is re-sealed once per write generation per
// group; every response builds its own cookie and computes the remaining
// MaxAge from the preserved absolute expiry.
func (s *Session) commitReadOnlyRekey(w http.ResponseWriter, c *cache, sc *requestScope, codec TokenCodec) error {
	g := sc.group
	authedKey := g.gen.keys[g.hit]

	for {
		writeGen := s.snapshotGeneration()

		if keysEqual(authedKey, writeGen.keys[0]) {
			// The authenticating key is already the current primary at the
			// registration decision point: the existing cookie needs no
			// reissue, and unmodified reads otherwise send no cookie.
			return nil
		}

		token, err := g.sharedSeal(writeGen)
		if err != nil {
			return err
		}

		// The registration moment is the write-generation decision point.
		// A rotation during the shared seal means this token was produced
		// for an older generation and must not reach the header.
		if s.snapshotGeneration().id != writeGen.id {
			continue
		}

		cookie := s.sessionCookie(token, c.Expiry)
		if len(cookie.String()) > 4096 {
			return ErrCookieTooLong
		}
		w.Header().Add("Vary", "Cookie")
		http.SetCookie(w, cookie)
		return nil
	}
}

// sessionCookie builds the outbound session cookie with the configured
// attributes and the original absolute expiry. Persistent cookies keep the
// historic rounding: Expires rounds up to the next second and MaxAge is the
// remaining duration rounded up to the nearest second, computed per response.
func (s *Session) sessionCookie(token string, expiry time.Time) *http.Cookie {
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
		cookie.Expires = time.Unix(expiry.Unix()+1, 0)
		cookie.MaxAge = int(time.Until(expiry).Seconds() + 1)
	}
	return cookie
}

func (s *Session) destroyCookie() *http.Cookie {
	return &http.Cookie{
		Name:     cookieName,
		Value:    "",
		Path:     s.Path,
		Domain:   s.Domain,
		Secure:   s.Secure,
		HttpOnly: s.HttpOnly,
		SameSite: s.SameSite,
		Expires:  time.Unix(1, 0),
		MaxAge:   -1,
	}
}
