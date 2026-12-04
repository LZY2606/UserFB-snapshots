// Copyright 2012 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"encoding/binary"
	"errors"
	"fmt"
	"net/http"
	"sort"
	"strconv"
	"strings"

	"github.com/gorilla/securecookie"
)

// Sharding constants.
const (
	// DefaultShardCookieBudget is the per-cookie byte budget used when
	// EnableSharding is called with a zero budget. The budget counts the
	// on-the-wire "name=value" pair of each cookie, which is what browsers
	// count against their traditional ~4096 byte per-cookie limit. It is set
	// conservatively below that limit so that the authenticated envelope
	// around every fragment still fits.
	DefaultShardCookieBudget = 3072

	// minShardCookieBudget is the smallest budget that can be configured.
	// Below this the envelope (gob header, timestamp and HMAC) leaves no
	// usable room for session data.
	minShardCookieBudget = 256

	// maxShardCookieBudget mirrors the default maxLength of securecookie:
	// a fragment value longer than this cannot be decoded anymore.
	maxShardCookieBudget = 4096

	// maxShardCount bounds the number of fragment cookies emitted for one
	// save so that a request cannot grow without limit.
	maxShardCount = 100

	// shardSeparator separates the session name from the fragment index.
	// It is a valid cookie token character and cannot appear inside an
	// encoded securecookie value.
	shardSeparator = "#"
)

// Sharding configuration errors.
var (
	errShardBudgetTooSmall = fmt.Errorf(
		"sessions: shard cookie budget must be at least %d bytes", minShardCookieBudget)
	errShardBudgetTooLarge = fmt.Errorf(
		"sessions: shard cookie budget must not exceed %d bytes", maxShardCookieBudget)
	errShardTooManyFragments = fmt.Errorf(
		"sessions: session requires more than %d cookie fragments", maxShardCount)
	errShardBudgetNoRoom = errors.New(
		"sessions: shard cookie budget is too small to hold a fragment envelope")
	errShardGeneration = errors.New(
		"sessions: failed to generate a shard generation")
)

// Errors returned when a group of fragment cookies cannot be accepted. They
// are deliberately fatal: the whole fragment group is rejected instead of
// partially reassembling it.
var (
	errShardDuplicateCookie = errors.New(
		"sessions: duplicated fragment cookie in request")
	errShardMalformedName = errors.New(
		"sessions: malformed fragment cookie name")
	errShardBadFragment = errors.New(
		"sessions: fragment cookie failed authentication or decoding")
	errShardMixedGroup = errors.New(
		"sessions: fragment cookies mix different save generations or totals")
	errShardIndexMismatch = errors.New(
		"sessions: fragment envelope index does not match its cookie name")
	errShardIndexOutOfRange = errors.New(
		"sessions: fragment index is outside the declared total")
	errShardIncompleteGroup = errors.New(
		"sessions: fragment group is missing one or more fragments")
)

// cookieFragment is the authenticated envelope stored in every fragment
// cookie. All metadata travels inside the securecookie encoding, so the HMAC
// covers the generation, the fragment order, the total and the payload.
type cookieFragment struct {
	// Generation identifies one Save call. Every fragment produced by the
	// same save shares the same value; fragments from different saves have
	// different values.
	Generation uint64
	// Index is the zero-based position of this fragment, starting at 0.
	Index int
	// Total is the number of fragments produced by the save.
	Total int
	// Data is one chunk of the fully encoded session value.
	Data string
}

// EnableSharding turns on explicit cookie sharding for this store. It is off
// by default and must be enabled deliberately.
//
// When enabled, Save encodes the session exactly as before but, if the
// encoded value does not fit within maxCookieBytes, splits it across several
// fragment cookies named "<session-name>#<index>". Each fragment carries an
// authenticated envelope holding a random generation id, its index and the
// total number of fragments. Sessions that still fit a single cookie keep
// using the legacy, non-sharded cookie, and legacy cookies remain readable
// whether sharding is enabled or not.
//
// maxCookieBytes is the maximum on-the-wire size, counted as
// len(name)+1+len(value) (the "name=value" pair), allowed for any single
// cookie. Pass 0 to use DefaultShardCookieBudget. No server-side storage is
// added.
//
// Fragment cookies are named "<session-name>#<index>"; avoid '#' inside the
// session name itself when sharding, since it is used as the fragment
// separator. A non-integer fragment suffix is always rejected rather than
// misread.
func (s *CookieStore) EnableSharding(maxCookieBytes int) error {
	if maxCookieBytes == 0 {
		maxCookieBytes = DefaultShardCookieBudget
	}
	if maxCookieBytes < minShardCookieBudget {
		return errShardBudgetTooSmall
	}
	if maxCookieBytes > maxShardCookieBudget {
		return errShardBudgetTooLarge
	}
	s.shardEnabled = true
	s.shardBudget = maxCookieBytes
	// The encoded session may legitimately exceed securecookie's 4096 byte
	// single-cookie cap before it is split, so its length check is disabled.
	// Every emitted fragment is still bounded by shardBudget, and the
	// reassembled value still has to pass the full HMAC verification.
	for _, codec := range s.Codecs {
		if sc, ok := codec.(*securecookie.SecureCookie); ok {
			sc.MaxLength(0)
		}
	}
	return nil
}

// requestHasCookie reports whether the request carries a cookie with name.
func requestHasCookie(r *http.Request, name string) bool {
	for _, c := range r.Cookies() {
		if c.Name == name {
			return true
		}
	}
	return false
}

// shardName returns the cookie name used for the fragment at index.
func shardName(sessionName string, index int) string {
	return sessionName + shardSeparator + strconv.Itoa(index)
}

// isShardName reports whether cookieName belongs to a fragment of the named
// session.
func isShardName(cookieName, sessionName string) bool {
	return strings.HasPrefix(cookieName, sessionName+shardSeparator)
}

// shardCookieNames returns the distinct fragment cookie names carried by the
// request for the named session, in sorted order.
func shardCookieNames(r *http.Request, sessionName string) []string {
	seen := make(map[string]struct{})
	for _, c := range r.Cookies() {
		if isShardName(c.Name, sessionName) {
			seen[c.Name] = struct{}{}
		}
	}
	names := make([]string, 0, len(seen))
	for name := range seen {
		names = append(names, name)
	}
	sort.Strings(names)
	return names
}

// parsedShard is one validated fragment plus the index encoded in its cookie
// name.
type parsedShard struct {
	nameIndex int
	fragment  cookieFragment
}

// parseShardGroup collects and validates every fragment cookie of the named
// session. It returns (nil, nil) when the request carries no fragment, in
// which case the caller falls back to the legacy single cookie.
//
// The group is accepted only when:
//   - no fragment cookie name is repeated,
//   - every fragment authenticates and decodes under one of the codecs,
//   - every fragment declares the same generation and total,
//   - the envelope index matches the cookie name and lies within [0,total),
//   - the indices present are exactly 0..total-1 with none missing.
//
// Any violation rejects the entire group; fragments are never partially
// reassembled.
func (s *CookieStore) parseShardGroup(r *http.Request, name string) ([]parsedShard, error) {
	// Preserve every raw cookie, including repeated names: r.Cookie() would
	// silently hide duplicates.
	valuesByName := make(map[string][]string)
	for _, c := range r.Cookies() {
		if isShardName(c.Name, name) {
			valuesByName[c.Name] = append(valuesByName[c.Name], c.Value)
		}
	}
	if len(valuesByName) == 0 {
		return nil, nil
	}

	names := make([]string, 0, len(valuesByName))
	for n := range valuesByName {
		names = append(names, n)
	}
	sort.Strings(names)

	shards := make([]parsedShard, 0, len(names))
	var (
		generation uint64
		total      int
	)
	for _, cookieName := range names {
		values := valuesByName[cookieName]
		if len(values) != 1 {
			return nil, errShardDuplicateCookie
		}
		nameIndex, err := strconv.Atoi(strings.TrimPrefix(cookieName, name+shardSeparator))
		if err != nil || nameIndex < 0 {
			return nil, errShardMalformedName
		}

		var fragment cookieFragment
		if err := securecookie.DecodeMulti(cookieName, values[0],
			&fragment, s.Codecs...); err != nil {
			return nil, fmt.Errorf("%w: %v", errShardBadFragment, err)
		}

		if len(shards) == 0 {
			generation = fragment.Generation
			total = fragment.Total
		} else if fragment.Generation != generation || fragment.Total != total {
			return nil, errShardMixedGroup
		}
		if fragment.Index != nameIndex {
			return nil, errShardIndexMismatch
		}
		if fragment.Total <= 0 || fragment.Index < 0 || fragment.Index >= fragment.Total {
			return nil, errShardIndexOutOfRange
		}
		shards = append(shards, parsedShard{nameIndex: nameIndex, fragment: fragment})
	}

	// Reject mixed groups that reused an index and require the exact cover
	// 0..total-1: a truncated prefix must not be accepted.
	present := make(map[int]struct{}, len(shards))
	for _, shard := range shards {
		if _, dup := present[shard.nameIndex]; dup {
			return nil, errShardDuplicateCookie
		}
		present[shard.nameIndex] = struct{}{}
	}
	if len(shards) != total {
		return nil, fmt.Errorf("%w: have %d of %d fragments",
			errShardIncompleteGroup, len(shards), total)
	}
	for i := 0; i < total; i++ {
		if _, ok := present[i]; !ok {
			return nil, fmt.Errorf("%w: fragment %d absent", errShardIncompleteGroup, i)
		}
	}
	sort.Slice(shards, func(i, j int) bool {
		return shards[i].nameIndex < shards[j].nameIndex
	})
	return shards, nil
}

// loadSession decodes the session cookie(s) for name into session. It is used
// by CookieStore.New regardless of whether sharding is enabled.
//
// Selection order, with no fallback that bypasses validation:
//  1. If fragment cookies are present, take the sharded path. A malformed,
//     incomplete or mixed group is an error even if a valid legacy single
//     cookie is also present; dropping fragments to downgrade to the old
//     cookie would let a tamperer force a stale session.
//  2. Otherwise read the legacy single cookie, which keeps working for
//     clients that never received fragments and across key rotation.
func (s *CookieStore) loadSession(r *http.Request, name string, session *Session) error {
	if !s.shardEnabled {
		return s.loadLegacyCookie(r, name, session)
	}

	shards, err := s.parseShardGroup(r, name)
	if err != nil {
		return err
	}
	if len(shards) == 0 {
		return s.loadLegacyCookie(r, name, session)
	}

	var assembled strings.Builder
	for _, shard := range shards {
		assembled.WriteString(shard.fragment.Data)
	}
	// The assembled value is the exact string produced by EncodeMulti on
	// save, so its original HMAC and timestamp still have to verify under one
	// of the codecs. This also rejects groups stitched together from two
	// saves even if each envelope is individually valid.
	if err := securecookie.DecodeMulti(name, assembled.String(),
		&session.Values, s.Codecs...); err != nil {
		return fmt.Errorf("sessions: reassembled sharded session %q is invalid: %w",
			name, err)
	}
	session.IsNew = false
	return nil
}

// loadLegacyCookie decodes the single non-sharded session cookie.
func (s *CookieStore) loadLegacyCookie(r *http.Request, name string, session *Session) error {
	c, err := r.Cookie(name)
	if err != nil {
		return nil
	}
	if err := securecookie.DecodeMulti(name, c.Value,
		&session.Values, s.Codecs...); err != nil {
		return err
	}
	session.IsNew = false
	return nil
}

// saveSharded writes an already encoded session, honoring the configured
// per-cookie budget and expiring fragment cookies that previous saves left
// behind.
func (s *CookieStore) saveSharded(r *http.Request, w http.ResponseWriter,
	session *Session, encoded string) error {
	name := session.Name()
	options := session.Options

	// Deleting a session (MaxAge < 0) removes the legacy cookie and every
	// fragment, including fragments from earlier generations. MaxAge == 0
	// keeps the browser-session semantics of a non-persistent cookie.
	if options.MaxAge < 0 {
		if requestHasCookie(r, name) {
			s.expireCookie(w, name, options)
		}
		for _, fragmentName := range shardCookieNames(r, name) {
			s.expireCookie(w, fragmentName, options)
		}
		return nil
	}

	// Everything fits in one cookie: keep the legacy wire format and retire
	// any fragments the browser still holds from a previous, larger save.
	if len(name)+1+len(encoded) <= s.shardBudget {
		http.SetCookie(w, NewCookie(name, encoded, options))
		for _, fragmentName := range shardCookieNames(r, name) {
			s.expireCookie(w, fragmentName, options)
		}
		return nil
	}

	generation, err := newShardGeneration()
	if err != nil {
		return err
	}
	chunks, err := s.splitEncoded(name, encoded, generation)
	if err != nil {
		return err
	}

	// A sharded save replaces a legacy single cookie, but only emit the
	// deletion when the request actually carried one.
	if requestHasCookie(r, name) {
		s.expireCookie(w, name, options)
	}

	written := make(map[int]struct{}, len(chunks))
	for i, chunk := range chunks {
		fragmentName := shardName(name, i)
		value, err := securecookie.EncodeMulti(fragmentName,
			cookieFragment{
				Generation: generation,
				Index:      i,
				Total:      len(chunks),
				Data:       chunk,
			}, s.Codecs...)
		if err != nil {
			return err
		}
		if len(fragmentName)+1+len(value) > s.shardBudget {
			// Invariant: splitEncoded only returns chunks that fit.
			return errShardBudgetNoRoom
		}
		http.SetCookie(w, NewCookie(fragmentName, value, options))
		written[i] = struct{}{}
	}

	// The session shrank (or an older generation used more fragments):
	// expire every fragment carried by the request that this save does not
	// replace.
	for _, fragmentName := range shardCookieNames(r, name) {
		index, err := strconv.Atoi(strings.TrimPrefix(fragmentName, name+shardSeparator))
		if err != nil {
			continue
		}
		if _, ok := written[index]; !ok {
			s.expireCookie(w, fragmentName, options)
		}
	}
	return nil
}

// splitEncoded cuts encoded into chunks such that every resulting fragment
// cookie, including its authenticated envelope, stays within the configured
// budget. The number of fragments is derived from the data instead of being
// guessed; a verification pass guarantees the budget is always met and the
// estimate only grows until it stabilizes.
func (s *CookieStore) splitEncoded(sessionName, encoded string,
	generation uint64) ([]string, error) {
	totalEstimate := 1
	for {
		chunks, err := s.cutChunks(sessionName, encoded, generation, totalEstimate)
		if err != nil {
			return nil, err
		}
		if s.fragmentsFit(sessionName, generation, chunks) {
			return chunks, nil
		}
		// A wider gob encoding of the real total may have pushed an envelope
		// over budget; redo the cut reserving space for one more fragment.
		// The estimate strictly increases and is bounded by maxShardCount.
		next := len(chunks) + 1
		if next <= totalEstimate {
			return nil, errShardBudgetNoRoom
		}
		totalEstimate = next
	}
}

// cutChunks greedily fills fragments up to the budget using binary search to
// find the largest payload each envelope can hold.
func (s *CookieStore) cutChunks(sessionName, encoded string,
	generation uint64, totalEstimate int) ([]string, error) {
	chunks := make([]string, 0, totalEstimate)
	rest := encoded
	for len(rest) > 0 {
		index := len(chunks)
		if index >= maxShardCount {
			return nil, errShardTooManyFragments
		}
		fragmentName := shardName(sessionName, index)
		available := s.shardBudget - len(fragmentName) - 1
		if available <= 0 {
			return nil, errShardBudgetNoRoom
		}
		limit := len(rest)
		if available < limit {
			limit = available
		}
		// Largest d in [0, limit] whose encoded envelope fits. The encoded
		// length is monotonic in the payload length; a rejected encoding
		// (for example securecookie's own length cap) counts as not fitting.
		dataLen := sort.Search(limit+1, func(d int) bool {
			n := s.fragmentValueLen(fragmentName, generation, index,
				totalEstimate, strings.Repeat("a", d))
			return n < 0 || n > available
		}) - 1
		if dataLen <= 0 {
			return nil, errShardBudgetNoRoom
		}
		chunks = append(chunks, rest[:dataLen])
		rest = rest[dataLen:]
	}
	return chunks, nil
}

// fragmentsFit re-encodes every chunk with the real total and checks the
// actual "name=value" size against the budget.
func (s *CookieStore) fragmentsFit(sessionName string, generation uint64,
	chunks []string) bool {
	total := len(chunks)
	for i, chunk := range chunks {
		fragmentName := shardName(sessionName, i)
		length := s.fragmentValueLen(fragmentName, generation, i, total, chunk)
		if length < 0 || len(fragmentName)+1+length > s.shardBudget {
			return false
		}
	}
	return true
}

// fragmentValueLen returns the encoded fragment value length for a payload,
// or -1 when securecookie refuses the encoding (for example because its own
// 4096 byte limit is exceeded). The real cookie name must be used because it
// is part of the authenticated input and therefore of the encoding.
func (s *CookieStore) fragmentValueLen(cookieName string,
	generation uint64, index, total int, data string) int {
	value, err := securecookie.EncodeMulti(cookieName,
		cookieFragment{
			Generation: generation,
			Index:      index,
			Total:      total,
			Data:       data,
		}, s.Codecs...)
	if err != nil {
		return -1
	}
	return len(value)
}

// expireCookie writes a deletion cookie for name using the same Path, Domain,
// SameSite, Secure and other attributes as the session, with MaxAge forced to
// -1 so the browser drops it immediately.
func (s *CookieStore) expireCookie(w http.ResponseWriter, name string,
	options *Options) {
	deletion := *options
	deletion.MaxAge = -1
	http.SetCookie(w, NewCookie(name, "", &deletion))
}

// newShardGeneration returns a random generation id shared by all fragments
// of one save.
func newShardGeneration() (uint64, error) {
	key := securecookie.GenerateRandomKey(8)
	if key == nil {
		return 0, errShardGeneration
	}
	return binary.BigEndian.Uint64(key), nil
}
