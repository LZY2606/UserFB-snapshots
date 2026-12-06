// Copyright 2026 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"net/http"
	"strconv"
	"strings"

	"github.com/gorilla/securecookie"
)

// Cookie sharding
//
// A CookieStore normally serializes the whole session into one signed cookie
// value. Some deployments (for example sessions carrying a large workspace
// layout) produce an encoded string that exceeds the per-cookie size limits
// enforced by browsers, proxies and securecookie itself.
//
// Sharding is opt-in via CookieStore.EnableSharding (or by assigning
// CookieStore.Sharding). When enabled, the session is still encoded exactly as
// before with securecookie; the encoded string is then split into fixed-size
// chunks and each chunk is emitted as its own cookie. The fragment cookie
// name carries a per-save generation code plus the shard index and total
// count:
//
//	<session-name>-gs-<generation>-<index>-<total>
//
// The fragment value is a raw byte chunk of the securecookie-encoded session.
// Because the chunks are concatenated back into the original encoded string
// before securecookie.DecodeMulti runs, the single MAC over the whole encoded
// session still authenticates every fragment. The generation/index/total
// metadata is validated strictly on read: a group with a missing, duplicated
// or out-of-range fragment, an inconsistent total, or fragments from two
// different saves is rejected as a whole.
//
// The ordinary single cookie named <session-name> remains the canonical
// representation for sessions that fit the budget and is always accepted on
// read, so cookies written before sharding was enabled keep working.

const (
	// shardNameMarker separates the session name from the shard metadata in
	// a fragment cookie name. The full grammar is
	// "<session-name>" + shardNameMarker + "<gen-hex>" + "-" + index + "-" + total.
	shardNameMarker = "-gs-"

	// shardGenBytes is the number of random bytes used to build a generation
	// code. The generation is encoded as 2*shardGenBytes lowercase hex chars.
	shardGenBytes = 16

	// DefaultShardMaxCookieBytes is the per-fragment cookie value budget used
	// when EnableSharding is called with a non-positive budget. It leaves
	// headroom below the widely supported ~4096 bytes per cookie limit once
	// the (short) fragment name and cookie attributes are accounted for; see
	// the capacity section in the README for the exact calculation.
	DefaultShardMaxCookieBytes = 4000
)

// ShardingOptions configures the explicit cookie sharding mode of a
// CookieStore. A nil *ShardingOptions (the default) keeps the historical
// single-cookie behavior.
type ShardingOptions struct {
	// MaxCookieBytes is the byte budget for the Value of each shard cookie.
	// The securecookie-encoded session is split into chunks of at most this
	// many bytes; each chunk becomes the value of one fragment.
	//
	// The budget counts fragment value bytes only. The fragment cookie name
	// additionally contains the session name, the "-gs-" marker, a 32-char
	// generation and the decimal index/total, so when targeting the common
	// 4096-byte per-cookie limit choose MaxCookieBytes with that name
	// overhead in mind (see the README "Cookie sharding for large sessions"
	// section and its Capacity calculation). A non-positive value is
	// normalized to DefaultShardMaxCookieBytes.
	MaxCookieBytes int
}

// ShardCount returns the number of fragment cookies required to carry
// encodedLen bytes of a securecookie-encoded session under this budget.
func (o *ShardingOptions) ShardCount(encodedLen int) int {
	budget := o.MaxCookieBytes
	if budget <= 0 {
		budget = DefaultShardMaxCookieBytes
	}
	if encodedLen <= 0 {
		return 0
	}
	return (encodedLen + budget - 1) / budget
}

// shardingConfig returns the normalized sharding configuration for s, or nil
// when sharding is not enabled.
func (s *CookieStore) shardingConfig() *ShardingOptions {
	if s.Sharding == nil {
		return nil
	}
	if s.Sharding.MaxCookieBytes <= 0 {
		s.Sharding.MaxCookieBytes = DefaultShardMaxCookieBytes
	}
	return s.Sharding
}

// EnableSharding explicitly turns on sharded cookies for s.
//
// maxCookieBytes is the per-fragment cookie value byte budget; the encoded
// session is split into chunks no larger than it. A non-positive budget
// selects DefaultShardMaxCookieBytes. EnableSharding returns s so it can be
// used in a chained initialization.
//
// Sessions whose encoded form fits the budget are still written as the
// ordinary single cookie, which keeps small sessions and pre-sharding cookies
// fully compatible. Larger sessions are written as a strict fragment group.
//
// Enabling sharding also clears securecookie's default 4096-byte encoded
// value cap on every codec of the store (MaxLength(0)), because the complete
// encoded session must be produced and verified before/after splitting.
// Configure the store before serving requests, as with MaxAge.
func (s *CookieStore) EnableSharding(maxCookieBytes int) *CookieStore {
	if maxCookieBytes <= 0 {
		maxCookieBytes = DefaultShardMaxCookieBytes
	}
	s.Sharding = &ShardingOptions{MaxCookieBytes: maxCookieBytes}
	for _, codec := range s.Codecs {
		if sc, ok := codec.(*securecookie.SecureCookie); ok {
			// 0 disables the length check; the shard budget is the size
			// control for emitted cookies.
			sc.MaxLength(0)
		}
	}
	return s
}

// newShardGeneration returns a fresh random generation code shared by all
// fragments of one save. A new code per save makes fragments from two saves
// trivially distinguishable.
func newShardGeneration() (string, error) {
	b := make([]byte, shardGenBytes)
	if _, err := rand.Read(b); err != nil {
		return "", err
	}
	return hex.EncodeToString(b), nil
}

// shardFragmentName builds the cookie name of fragment index (0-based) of
// total fragments for the given generation.
func shardFragmentName(sessionName, gen string, index, total int) string {
	return sessionName + shardNameMarker + gen + "-" +
		strconv.Itoa(index) + "-" + strconv.Itoa(total)
}

// parseShardFragmentName parses a fragment cookie name.
//
// It returns ok=false, malformed=false when cookieName is not a fragment name
// of sessionName (for example the legacy canonical cookie). It returns
// malformed=true when the name carries the shard marker but does not match the
// strict fragment grammar; callers must treat such a cookie as a bad fragment
// and reject the group.
func parseShardFragmentName(cookieName, sessionName string) (gen string, index, total int, ok bool, malformed bool) {
	prefix := sessionName + shardNameMarker
	if !strings.HasPrefix(cookieName, prefix) {
		return "", 0, 0, false, false
	}
	rest := cookieName[len(prefix):]
	parts := strings.Split(rest, "-")
	if len(parts) != 3 {
		return "", 0, 0, false, true
	}
	gen = parts[0]
	if len(gen) != hex.EncodedLen(shardGenBytes) {
		return "", 0, 0, false, true
	}
	if _, err := hex.DecodeString(gen); err != nil {
		return "", 0, 0, false, true
	}
	index, errIndex := strconv.Atoi(parts[1])
	total, errTotal := strconv.Atoi(parts[2])
	if errIndex != nil || errTotal != nil || index < 0 || total <= 0 ||
		parts[1] != strconv.Itoa(index) || parts[2] != strconv.Itoa(total) {
		return "", 0, 0, false, true
	}
	return gen, index, total, true, false
}

// splitEncodedSession splits the encoded session string into chunks of at
// most budget bytes. The encoded string is ASCII (base64url), so byte-wise
// slicing and concatenation preserve it exactly.
func splitEncodedSession(encoded string, budget int) []string {
	if budget <= 0 {
		budget = DefaultShardMaxCookieBytes
	}
	total := (len(encoded) + budget - 1) / budget
	chunks := make([]string, 0, total)
	for start := 0; start < len(encoded); start += budget {
		end := start + budget
		if end > len(encoded) {
			end = len(encoded)
		}
		chunks = append(chunks, encoded[start:end])
	}
	return chunks
}

// collectShardCookieNames returns the distinct fragment cookie names sent in
// r for sessionName, in first-seen order. Unlike the group validator it does
// not parse the metadata: it is used to emit deletion cookies for every
// fragment of previous generations, including malformed names.
func collectShardCookieNames(r *http.Request, sessionName string) []string {
	prefix := sessionName + shardNameMarker
	seen := make(map[string]struct{})
	var names []string
	for _, c := range r.Cookies() {
		if !strings.HasPrefix(c.Name, prefix) {
			continue
		}
		if _, ok := seen[c.Name]; ok {
			continue
		}
		seen[c.Name] = struct{}{}
		names = append(names, c.Name)
	}
	return names
}

// readShardGroup collects and strictly validates the shard cookies sent in r
// for sessionName and reassembles the encoded session.
//
// Selection order is explicit and fail-closed:
//
//   - If the request carries no fragment cookies, sharded=false is returned
//     and the caller uses the legacy single-cookie path.
//   - If any fragment cookie is present, the request is handled as a sharded
//     request. The whole group must share one generation and total, contain
//     every index exactly once in [0,total), and have parseable metadata.
//     Any violation returns an error and the legacy cookie is never used as a
//     fallback; doing otherwise would let a broken/partial shard group
//     silently downgrade to older data and bypass the group checks.
//
// The returned encoded string is the exact concatenation of the chunks and
// still has to pass securecookie.DecodeMulti (including key rotation).
func readShardGroup(r *http.Request, sessionName string) (encoded string, sharded bool, err error) {
	var (
		gen   string
		total int
		// chunks maps shard index to its value.
		chunks = make(map[int]string)
		count  int
	)
	for _, c := range r.Cookies() {
		g, index, n, ok, malformed := parseShardFragmentName(c.Name, sessionName)
		if malformed {
			return "", true, fmt.Errorf("sessions: malformed shard cookie %q for session %q", c.Name, sessionName)
		}
		if !ok {
			continue
		}
		count++
		if gen == "" {
			gen, total = g, n
		} else if g != gen {
			return "", true, fmt.Errorf(
				"sessions: shard cookies for session %q mix generation %q with %q; rejecting the whole group",
				sessionName, gen, g)
		}
		if n != total {
			return "", true, fmt.Errorf(
				"sessions: inconsistent shard total for session %q: %d and %d",
				sessionName, total, n)
		}
		if index >= total {
			return "", true, fmt.Errorf(
				"sessions: shard index %d is out of range 0..%d for session %q",
				index, total-1, sessionName)
		}
		if _, duplicated := chunks[index]; duplicated {
			return "", true, fmt.Errorf(
				"sessions: duplicate shard %d of %d for session %q", index, total, sessionName)
		}
		chunks[index] = c.Value
	}

	if count == 0 {
		return "", false, nil
	}
	if count != total || len(chunks) != total {
		return "", true, fmt.Errorf(
			"sessions: incomplete shard group for session %q: received %d fragment(s), group declares total %d; rejecting the whole group",
			sessionName, count, total)
	}

	var builder strings.Builder
	for i := 0; i < total; i++ {
		chunk, ok := chunks[i]
		if !ok {
			return "", true, fmt.Errorf(
				"sessions: missing shard %d of %d for session %q; rejecting the whole group",
				i, total, sessionName)
		}
		builder.WriteString(chunk)
	}
	return builder.String(), true, nil
}

// newExpiryCookie builds a cookie that instructs clients to delete name. The
// scope attributes (Path, Domain, SameSite, Secure, HttpOnly, Partitioned)
// are copied from opts so the deletion is accepted for the same cookie scope
// as the cookie being removed; MaxAge is forced to -1 and Expires to the
// past by NewCookie.
func newExpiryCookie(name string, opts *Options) *http.Cookie {
	expireOpts := &Options{}
	if opts != nil {
		*expireOpts = *opts
	}
	expireOpts.MaxAge = -1
	return NewCookie(name, "", expireOpts)
}

// expireRequestShards emits deletion cookies for every fragment name present
// in the request. This removes fragments left by earlier saves when a session
// shrinks (either back to one cookie or to a smaller new group).
func (s *CookieStore) expireRequestShards(r *http.Request, w http.ResponseWriter, session *Session) {
	for _, fragmentName := range collectShardCookieNames(r, session.Name()) {
		http.SetCookie(w, newExpiryCookie(fragmentName, session.Options))
	}
}

// clearAllSessionCookies emits deletion cookies for the canonical session
// cookie and for every fragment name present in the request, covering all
// generations. Used when a session is deleted (Options.MaxAge < 0).
func (s *CookieStore) clearAllSessionCookies(r *http.Request, w http.ResponseWriter, session *Session) {
	http.SetCookie(w, newExpiryCookie(session.Name(), session.Options))
	s.expireRequestShards(r, w, session)
}

// writeShardCookies writes a fresh, strict fragment group for encoded and
// expires all fragments of previous saves (and the legacy canonical cookie
// when the request still carried it).
func (s *CookieStore) writeShardCookies(r *http.Request, w http.ResponseWriter,
	session *Session, budget int, encoded string) error {
	gen, err := newShardGeneration()
	if err != nil {
		return fmt.Errorf("sessions: failed to generate shard generation: %w", err)
	}
	chunks := splitEncodedSession(encoded, budget)
	total := len(chunks)
	if total == 0 {
		return fmt.Errorf("sessions: refusing to shard an empty encoded session for %q", session.Name())
	}

	// Expire earlier generations first. New fragment names include the new
	// generation, so there is no name overlap with the deletion cookies.
	s.expireRequestShards(r, w, session)
	if _, errCookie := r.Cookie(session.Name()); errCookie == nil {
		http.SetCookie(w, newExpiryCookie(session.Name(), session.Options))
	}

	for i, chunk := range chunks {
		fragmentName := shardFragmentName(session.Name(), gen, i, total)
		http.SetCookie(w, NewCookie(fragmentName, chunk, session.Options))
	}
	return nil
}
