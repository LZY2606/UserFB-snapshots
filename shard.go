// Copyright 2012 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"crypto/rand"
	"encoding/base64"
	"errors"
	"fmt"
	"net/http"
	"strconv"
	"strings"

	"github.com/gorilla/securecookie"
)

const (
	// shardCookiePrefix is prepended to every shard cookie name. The session
	// name is base64url encoded after it so that names of one session can
	// never be mistaken for fragments of another session.
	shardCookiePrefix = "__gorilla_sessions__"

	// shardNameSeparator ends the encoded session name in a fragment cookie
	// name. "~" is a valid cookie-name character that base64url cannot
	// produce, so an encoded name can never contain or extend across it and
	// the name/index boundary is unambiguous.
	shardNameSeparator = "~"

	// shardPayloadVersion identifies the fragment envelope format.
	shardPayloadVersion = "1"

	// shardGenerationBytes is the amount of randomness used to identify one
	// Save() call. Its encoded length is fixed.
	shardGenerationBytes = 16

	// shardGenerationLength is the fixed character length of a generation
	// identifier (base64url of shardGenerationBytes, without padding).
	shardGenerationLength = 22

	// maxAcceptedShards is a hard upper bound applied while decoding. It
	// protects against malformed, oversized fragment sets. Saving is limited
	// separately by ShardOptions.MaxShards.
	maxAcceptedShards = MaxSupportedShards
)

var (
	// ErrInvalidShardGroup is returned when a request contains shard cookies,
	// but they cannot be assembled into exactly one complete, valid Save().
	// This includes missing fragments, duplicate fragments, malformed or
	// forged fragments, and fragments from two different saves.
	ErrInvalidShardGroup = errors.New("sessions: invalid shard group")

	// ErrShardBudgetTooSmall is returned when ShardOptions.MaxBytes cannot
	// hold even the smallest fragment envelope.
	ErrShardBudgetTooSmall = errors.New("sessions: shard cookie byte budget is too small")

	// ErrTooManyShards is returned when a session needs more fragments than
	// ShardOptions.MaxShards allows.
	ErrTooManyShards = errors.New("sessions: session needs too many shards")
)

// DefaultMaxShards is used by ShardOptions when MaxShards is zero.
//
// Browsers impose limits on the number of cookies per domain (the RFC 6265
// minimum is 50; current browsers allow considerably more), and HTTP clients
// and proxies may cap total header size. Keeping the default at 32 leaves
// room for other cookies. Increase it only after checking the limits of the
// clients you support; MaxSupportedShards is the hard ceiling.
const DefaultMaxShards = 32

// ShardOptions configures the explicitly enabled sharded cookie mode of a
// CookieStore. Sharding is disabled unless EnableSharding is called.
type ShardOptions struct {
	// MaxBytes is the maximum length, in bytes, of the encoded value of each
	// shard cookie. It does not include the cookie name or attributes such
	// as Path and Secure; see the README section on capacity planning before
	// choosing a value close to a browser's per-cookie limit.
	//
	// MaxBytes must be greater than zero.
	MaxBytes int

	// MaxShards is the maximum number of fragments a single Save may emit.
	// Zero selects DefaultMaxShards. It must not be negative, and it is capped
	// at MaxSupportedShards.
	MaxShards int
}

// MaxSupportedShards is the largest value accepted for
// ShardOptions.MaxShards.
//
// The bound exists because every fragment is an independent cookie in the
// request's Cookie header. Go's net/http silently drops the entire Cookie
// header when it contains more than a few thousand cookies (see
// defaultCookieMaxNum in net/http), which would make the session unreadable.
// Browsers also apply their own per-domain limits, commonly much lower.
const MaxSupportedShards = 512

// EnableSharding turns on sharded cookie sessions for this CookieStore and
// applies options.
//
// In sharded mode CookieStore.Save encodes the session once, splits the
// encoded value into fragments that each fit within options.MaxBytes, and
// writes every fragment as its own cookie. CookieStore.New still reads legacy
// single-cookie sessions when no fragment cookies are present.
//
// EnableSharding disables securecookie's per-value MaxLength on any
// *securecookie.SecureCookie codecs owned by the store, because the session
// is encoded in full before it is split. Custom Codec implementations must
// likewise be able to encode and decode the full session value.
//
// The store must not share those codec instances with another store that
// keeps sharding disabled: the MaxLength change applies to the codec, not to
// this CookieStore. Create separate codecs (for example with separate
// NewCookieStore calls) when both modes are used side by side.
//
// The public Session.Get, Session.Save and Registry APIs are unchanged.
//
// Calling EnableSharding again replaces the fragment budget for subsequent
// saves. This does not change how up to MaxShards fragments are named, so
// cookies issued under a smaller budget remain readable; cookies issued under
// a larger MaxShards setting may use index names beyond the new limit and are
// rejected as a malformed group rather than accepted partially. Because of
// that, re-enable the same options at every startup and avoid lowering
// MaxShards while older fragments may still be in circulation.
func (s *CookieStore) EnableSharding(options ShardOptions) error {
	if options.MaxBytes <= 0 {
		return fmt.Errorf("sessions: ShardOptions.MaxBytes must be positive")
	}
	if options.MaxShards < 0 {
		return fmt.Errorf("sessions: ShardOptions.MaxShards must not be negative")
	}
	if options.MaxShards == 0 {
		options.MaxShards = DefaultMaxShards
	}
	if options.MaxShards > maxAcceptedShards {
		return fmt.Errorf("sessions: ShardOptions.MaxShards must not exceed %d", maxAcceptedShards)
	}

	// A sharded session must be encoded in full before it is split, and the
	// full value is not length-limited by the per-cookie budget. Decoding the
	// reassembled value has the same requirement.
	for _, codec := range s.Codecs {
		if sc, ok := codec.(*securecookie.SecureCookie); ok {
			sc.MaxLength(0)
		}
	}

	s.shards = &options
	return nil
}

// ShardingEnabled reports whether sharded mode has been explicitly enabled.
func (s *CookieStore) ShardingEnabled() bool {
	return s.shards != nil
}

// ShardCapacity returns the number of characters of the base64-encoded
// session value that fit in one complete fragment group. It returns 0 when
// sharding is disabled.
//
// The returned value is a capacity in encoded-session characters, not in
// application bytes: encoding sessions with encoding/gob and then
// securecookie expands the raw values (roughly 1.85x to 1.9x for the default
// codecs). See the README section on capacity planning for a worked example.
//
// The estimate is conservative: it sizes every fragment against the largest
// total and index that ShardOptions.MaxShards permits.
func (s *CookieStore) ShardCapacity() (int, error) {
	if s.shards == nil {
		return 0, nil
	}
	// A synthetic generation of the same fixed length as a real one makes
	// the result independent of per-save randomness.
	generation := strings.Repeat("A", shardGenerationLength)
	chunk, err := s.shardChunkLength(generation, s.shards)
	if err != nil {
		return 0, err
	}
	return chunk * s.shards.MaxShards, nil
}

// shardCookiePrefixFor returns the cookie name prefix reserved for fragments
// of the named session.
func shardCookiePrefixFor(name string) string {
	return shardCookiePrefix + base64.RawURLEncoding.EncodeToString([]byte(name)) +
		shardNameSeparator
}

// shardCookieName returns the cookie name for fragment index of the named
// session.
func shardCookieName(name string, index int) string {
	return shardCookiePrefixFor(name) + strconv.Itoa(index)
}

// shardCookie is one fragment read from a request.
type shardCookie struct {
	index int
	name  string
	value string
}

// shardPayload is the authenticated envelope stored in every fragment.
type shardPayload struct {
	generation string
	total      int
	index      int
	chunk      string
}

// collectShards returns all fragment cookies belonging to name. The bool
// reports whether any shard cookie name was present at all. A malformed or
// duplicate name is itself an invalid group: callers must not fall back to
// the legacy cookie in that case.
//
// Because the separator after the encoded session name cannot occur in the
// base64url alphabet, a prefix match identifies this session exactly; a
// fragment of a differently named session never matches.
func collectShards(r *http.Request, name string) ([]shardCookie, bool, error) {
	prefix := shardCookiePrefixFor(name)
	seen := make(map[int]shardCookie)
	present := false

	// Use Cookies rather than Cookie so that duplicate names from a manually
	// constructed request are observable.
	for _, c := range r.Cookies() {
		if !strings.HasPrefix(c.Name, prefix) {
			continue
		}
		present = true
		suffix := c.Name[len(prefix):]
		index, err := strconv.Atoi(suffix)
		if err != nil || index < 0 || strconv.Itoa(index) != suffix {
			return nil, true, fmt.Errorf("%w: malformed shard cookie name %q",
				ErrInvalidShardGroup, c.Name)
		}
		if _, duplicate := seen[index]; duplicate {
			return nil, true, fmt.Errorf("%w: duplicate shard index %d",
				ErrInvalidShardGroup, index)
		}
		seen[index] = shardCookie{index: index, name: c.Name, value: c.Value}
	}

	cookies := make([]shardCookie, 0, len(seen))
	for _, c := range seen {
		cookies = append(cookies, c)
	}
	return cookies, present, nil
}

// decodeShard verifies and parses one fragment envelope. The cookie name is
// part of securecookie's MAC input, so renaming a fragment also invalidates
// it; the explicit name/index check below is an additional guard.
func (s *CookieStore) decodeShard(c shardCookie) (shardPayload, error) {
	// Reject oversized fragments before doing any HMAC work. Savers are held
	// to MaxBytes; a client has no reason to send a larger fragment, and the
	// full-value decoding path deliberately has no securecookie MaxLength.
	if len(c.value) > s.shards.MaxBytes {
		return shardPayload{}, fmt.Errorf(
			"%w: shard cookie %q is %d bytes, budget is %d",
			ErrInvalidShardGroup, c.name, len(c.value), s.shards.MaxBytes)
	}

	var payload []byte
	if err := securecookie.DecodeMulti(c.name, c.value, &payload,
		s.Codecs...); err != nil {
		return shardPayload{}, fmt.Errorf(
			"%w: cannot authenticate shard cookie %q: %v",
			ErrInvalidShardGroup, c.name, err)
	}

	parts := strings.SplitN(string(payload), "|", 5)
	if len(parts) != 5 || parts[0] != shardPayloadVersion {
		return shardPayload{}, fmt.Errorf(
			"%w: malformed shard payload in %q", ErrInvalidShardGroup, c.name)
	}

	total, errTotal := strconv.Atoi(parts[2])
	index, errIndex := strconv.Atoi(parts[3])
	generation, chunk := parts[1], parts[4]
	if errTotal != nil || errIndex != nil ||
		total < 1 || total > maxAcceptedShards ||
		index < 0 || index >= total ||
		generation == "" ||
		index != c.index {
		return shardPayload{}, fmt.Errorf(
			"%w: inconsistent shard payload in %q", ErrInvalidShardGroup, c.name)
	}

	return shardPayload{
		generation: generation,
		total:      total,
		index:      index,
		chunk:      chunk,
	}, nil
}

// decodeShardCookies validates a complete fragment set and decodes the
// reassembled session into session.Values.
//
// Every fragment must authenticate, all fragments must carry the same
// generation and total, the indexes must cover 0..total-1 exactly once, and
// the reassembled value must decode. Any failure rejects the whole group.
//
// This is deliberately all-or-nothing: a group is never accepted because a
// prefix of it happens to decode, and the legacy single cookie is never tried
// as a fallback (the caller only reaches here when fragments are present).
func (s *CookieStore) decodeShardCookies(name string, session *Session, cookies []shardCookie) error {
	payloads := make([]shardPayload, 0, len(cookies))
	var generation string
	var total int
	for _, c := range cookies {
		payload, err := s.decodeShard(c)
		if err != nil {
			return err
		}
		if generation == "" {
			generation, total = payload.generation, payload.total
		} else if payload.generation != generation || payload.total != total {
			return fmt.Errorf(
				"%w: fragments belong to different saves", ErrInvalidShardGroup)
		}
		payloads = append(payloads, payload)
	}

	if total < 1 || total > maxAcceptedShards {
		return fmt.Errorf("%w: invalid fragment total %d",
			ErrInvalidShardGroup, total)
	}
	if len(cookies) != total {
		return fmt.Errorf(
			"%w: have %d fragments, want %d", ErrInvalidShardGroup, len(cookies), total)
	}

	chunks := make([]string, total)
	for _, payload := range payloads {
		if payload.index < 0 || payload.index >= total || chunks[payload.index] != "" {
			return fmt.Errorf("%w: inconsistent fragment indexes", ErrInvalidShardGroup)
		}
		chunks[payload.index] = payload.chunk
	}
	for index, chunk := range chunks {
		if chunk == "" {
			return fmt.Errorf("%w: missing fragment %d", ErrInvalidShardGroup, index)
		}
	}

	if err := securecookie.DecodeMulti(name, strings.Join(chunks, ""),
		&session.Values, s.Codecs...); err != nil {
		return fmt.Errorf("%w: reassembled session cannot be decoded: %v",
			ErrInvalidShardGroup, err)
	}
	return nil
}

// shardChunkLength returns the largest chunk length whose fragment envelope
// still fits options.MaxBytes.
//
// The sample payload uses the largest total and index that a Save under these
// options can emit. Real fragments use the same generation length and at most
// the same number of decimal digits, so their envelopes are never larger.
// securecookie's output size does not depend on the cookie name, so the
// result is independent of the session name.
func (s *CookieStore) shardChunkLength(generation string, options *ShardOptions) (int, error) {
	sampleIndex := options.MaxShards - 1
	sampleName := shardCookieName("sample-session-name", sampleIndex)
	encode := func(chunk int) (int, error) {
		payload := fmt.Sprintf("%s|%s|%d|%d|%s",
			shardPayloadVersion, generation, options.MaxShards, sampleIndex,
			strings.Repeat("A", chunk))
		value, err := securecookie.EncodeMulti(sampleName, []byte(payload), s.Codecs...)
		if err != nil {
			return 0, err
		}
		return len(value), nil
	}
	fits := func(chunk int) (bool, error) {
		size, err := encode(chunk)
		if err != nil {
			return false, err
		}
		return size <= options.MaxBytes, nil
	}

	ok, err := fits(1)
	if err != nil {
		return 0, err
	}
	if !ok {
		return 0, fmt.Errorf(
			"%w: %d bytes cannot hold the smallest fragment envelope",
			ErrShardBudgetTooSmall, options.MaxBytes)
	}

	low, high := 1, options.MaxBytes
	for low < high {
		mid := low + (high-low+1)/2
		ok, err := fits(mid)
		if err != nil {
			return 0, err
		}
		if ok {
			low = mid
		} else {
			high = mid - 1
		}
	}
	return low, nil
}

// newShardGeneration returns the random identifier shared by every fragment
// of one Save. It is authenticated as part of each fragment.
func newShardGeneration() (string, error) {
	key := make([]byte, shardGenerationBytes)
	if _, err := rand.Read(key); err != nil {
		return "", fmt.Errorf("sessions: cannot generate shard generation: %w", err)
	}
	return base64.RawURLEncoding.EncodeToString(key), nil
}

// encodeShardCookies encodes the session once and splits it into authenticated
// fragments.
func (s *CookieStore) encodeShardCookies(session *Session) ([]shardCookie, error) {
	// Encoding the whole value deliberately happens before splitting. The
	// per-fragment cookies are individually authenticated envelopes around
	// chunks of this value; reassembly is validated as a group on read.
	encoded, err := securecookie.EncodeMulti(session.Name(), session.Values,
		s.Codecs...)
	if err != nil {
		return nil, err
	}

	generation, err := newShardGeneration()
	if err != nil {
		return nil, err
	}
	chunkLength, err := s.shardChunkLength(generation, s.shards)
	if err != nil {
		return nil, err
	}
	// The chunk length is computed against the largest total and index a Save
	// under these options can emit, so every fragment of the actual (smaller)
	// total is no larger than the sample envelope.
	if len(generation) != shardGenerationLength {
		return nil, fmt.Errorf("sessions: unexpected shard generation length %d",
			len(generation))
	}

	total := (len(encoded) + chunkLength - 1) / chunkLength
	if total < 1 {
		total = 1
	}
	if total > s.shards.MaxShards {
		return nil, fmt.Errorf(
			"%w: need %d fragments, limit is %d",
			ErrTooManyShards, total, s.shards.MaxShards)
	}

	cookies := make([]shardCookie, total)
	for index := 0; index < total; index++ {
		start := index * chunkLength
		end := start + chunkLength
		if end > len(encoded) {
			end = len(encoded)
		}
		payload := fmt.Sprintf("%s|%s|%d|%d|%s",
			shardPayloadVersion, generation, total, index, encoded[start:end])
		cookieName := shardCookieName(session.Name(), index)
		value, err := securecookie.EncodeMulti(cookieName, []byte(payload),
			s.Codecs...)
		if err != nil {
			return nil, fmt.Errorf("sessions: cannot encode shard %d: %w", index, err)
		}
		if len(value) > s.shards.MaxBytes {
			return nil, fmt.Errorf(
				"%w: shard %d encoded to %d bytes, budget is %d",
				ErrShardBudgetTooSmall, index, len(value), s.shards.MaxBytes)
		}
		cookies[index] = shardCookie{index: index, name: cookieName, value: value}
	}
	return cookies, nil
}

// saveSharded writes all fragments, expires fragments left over from a larger
// previous save, and removes any legacy single cookie observed in the request.
//
// A failed Save emits nothing: fragment encoding, budget checks and the
// MaxShards limit all happen before the first Set-Cookie header.
func (s *CookieStore) saveSharded(r *http.Request, w http.ResponseWriter,
	session *Session) error {
	var fragments []shardCookie
	var err error

	// MaxAge < 0 means delete the session. MaxAge == 0 is still a session
	// cookie in CookieStore and must be saved normally.
	opts := session.Options
	if opts.MaxAge >= 0 {
		fragments, err = s.encodeShardCookies(session)
		if err != nil {
			return err
		}
		for _, fragment := range fragments {
			http.SetCookie(w, NewCookie(fragment.name, fragment.value, opts))
		}
	}

	// Anything under this session's reserved prefix that was not just written
	// is stale: either a surplus fragment from a larger previous save, a
	// malformed leftover, or (for deletion) every fragment. The legacy cookie
	// using the session name itself is expired too, so it cannot resurface
	// once the fragment set is gone. When deleting, the legacy cookie is
	// expired unconditionally, matching the single-cookie behaviour.
	keep := make(map[string]bool, len(fragments))
	for _, fragment := range fragments {
		keep[fragment.name] = true
	}
	prefix := shardCookiePrefixFor(session.Name())
	deleteOptions := *opts
	deleteOptions.MaxAge = -1
	expire := func(name string) {
		if !keep[name] {
			keep[name] = true // never emit the same deletion twice
			http.SetCookie(w, NewCookie(name, "", &deleteOptions))
		}
	}
	for _, c := range r.Cookies() {
		if c.Name == session.Name() || strings.HasPrefix(c.Name, prefix) {
			expire(c.Name)
		}
	}
	if opts.MaxAge < 0 {
		expire(session.Name())
	}
	return nil
}
