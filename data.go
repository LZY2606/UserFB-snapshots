package scs

import (
	"context"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"fmt"
	"sort"
	"sync"
	"sync/atomic"
	"time"
)

// Status represents the state of the session data during a request cycle.
type Status int

const (
	// Unmodified indicates that the session data hasn't been changed in the
	// current request cycle.
	Unmodified Status = iota

	// Modified indicates that the session data has been changed in the current
	// request cycle.
	Modified

	// Destroyed indicates that the session data has been destroyed in the
	// current request cycle.
	Destroyed

	// Committed indicates that the session data has been committed to the store
	// and no modifications have been made to it since.
	Committed
)

type sessionData struct {
	deadline time.Time
	expiry   time.Time
	// now is the fixed read point for the current request cycle. It is
	// captured once in Load (from the configured Clock) and every per-key
	// expiry check uses it, so the visibility of a key is stable for the
	// whole request even if the clock (or wall time) advances while the
	// response is being rendered.
	now time.Time

	status Status
	token  string
	values map[string]interface{}
	// keyExpiries maps a key to its absolute independent expiry time, as set
	// by PutWithExpiry. Keys absent from this map follow the session
	// lifetime. The map is persisted by the Codec as a separate payload
	// field, so its key namespace never collides with application keys in
	// values.
	keyExpiries map[string]time.Time
	// cleaned is set when expired per-key entries have been removed from
	// the in-memory data. LoadAndSave uses it to persist the cleanup with
	// a normal Commit without the application having made a modification.
	cleaned bool

	mu sync.Mutex
}

func newSessionData(lifetime, idleTimeout time.Duration) *sessionData {
	return newSessionDataAt(lifetime, idleTimeout, time.Now())
}

func newSessionDataAt(lifetime, idleTimeout time.Duration, now time.Time) *sessionData {
	deadline := now.Add(lifetime).UTC()

	sd := sessionData{
		deadline:    deadline,
		expiry:      deadline,
		now:         now,
		status:      Unmodified,
		values:      make(map[string]interface{}),
		keyExpiries: make(map[string]time.Time),
	}

	if idleTimeout > 0 {
		idleExpiry := now.Add(idleTimeout).UTC()
		sd.expiry = minTime(sd.deadline, idleExpiry)
	}

	return &sd
}

func minTime(a, b time.Time) time.Time {
	if a.Before(b) {
		return a
	}
	return b
}

// keyExpiredAt reports whether a key with the given independent expiry is
// expired at the fixed read instant now. The expiry boundary is inclusive:
// a key whose expiry equals now is treated as expired, matching the session
// deadline check in Load.
func keyExpiredAt(expiresAt, now time.Time) bool {
	return !expiresAt.After(now)
}

// purgeExpiredKeys removes all per-key entries that have expired at the
// session data's fixed read point. Only expired entries are touched: values
// without an independent expiry and still-valid expiring values are left
// exactly as they were. When anything is removed the cleaned flag is set so
// the middleware can persist the cleanup.
//
// Callers must hold sd.mu.
func (sd *sessionData) purgeExpiredKeys() bool {
	removed := false

	for key, expiresAt := range sd.keyExpiries {
		if keyExpiredAt(expiresAt, sd.now) {
			delete(sd.values, key)
			delete(sd.keyExpiries, key)
			removed = true
		}
	}

	if removed {
		sd.cleaned = true
	}

	return removed
}

// Load retrieves the session data for the given token from the session store,
// and returns a new context.Context containing the session data. If no matching
// token is found then this will create a new session.
//
// Most applications will use the LoadAndSave() middleware and will not need to
// use this method.
func (s *SessionManager) Load(ctx context.Context, token string) (context.Context, error) {
	if _, ok := ctx.Value(s.ContextKey).(*sessionData); ok {
		return ctx, nil
	}

	// Capture the fixed read point for this request before touching the
	// store. All per-key expiry checks for the remainder of the request
	// use this instant.
	readAt := s.now()

	if token == "" {
		return s.addSessionDataToContext(ctx, newSessionDataAt(s.Lifetime, s.IdleTimeout, readAt)), nil
	}

	b, found, err := s.doStoreFind(ctx, token)
	if err != nil {
		return nil, err
	} else if !found {
		return s.addSessionDataToContext(ctx, newSessionDataAt(s.Lifetime, s.IdleTimeout, readAt)), nil
	}

	sd := &sessionData{
		status:      Unmodified,
		token:       token,
		now:         readAt,
		values:      make(map[string]interface{}),
		keyExpiries: make(map[string]time.Time),
	}

	sd.deadline, sd.values, sd.keyExpiries, err = s.decodeSession(b)
	if err != nil {
		return nil, err
	}
	if sd.values == nil {
		sd.values = make(map[string]interface{})
	}
	if sd.keyExpiries == nil {
		sd.keyExpiries = make(map[string]time.Time)
	}

	// If the deadline has already passed, do not restore the session. Returning
	// a fresh session here prevents an expired absolute deadline from being
	// accepted when the store still has the row.
	if !sd.deadline.After(readAt) {
		return s.addSessionDataToContext(ctx, newSessionDataAt(s.Lifetime, s.IdleTimeout, readAt)), nil
	}

	// By default, set the expiry time to the deadline.
	sd.expiry = sd.deadline

	// If an idle timeout is being used, set the expiry to whichever comes first
	// between the session deadline and idleTimeout expiry. We also set the status
	// to Modified, which will force the session data to be re-committed to the
	// session store with the updated new expiry time.
	if s.IdleTimeout > 0 {
		idleExpiry := readAt.Add(s.IdleTimeout).UTC()

		sd.expiry = minTime(sd.deadline, idleExpiry)
		sd.status = Modified
	}

	// Apply the fixed read point to the per-key expiries once, up front. This
	// makes key visibility stable for the whole request and records that
	// cleanup is needed when expired entries were found, so LoadAndSave can
	// persist the cleaned data.
	sd.mu.Lock()
	sd.purgeExpiredKeys()
	sd.mu.Unlock()

	return s.addSessionDataToContext(ctx, sd), nil
}

// Commit saves the session data to the session store and returns the session
// token and expiry time.
//
// Most applications will use the LoadAndSave() middleware and will not need to
// use this method.
func (s *SessionManager) Commit(ctx context.Context) (string, time.Time, error) {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	if sd.token == "" {
		var err error
		if sd.token, err = generateToken(); err != nil {
			return "", time.Time{}, err
		}
	}

	// Remove any entries that are expired at this request's fixed read point
	// before encoding, so expired keys are never written back to the store.
	sd.purgeExpiredKeys()

	b, err := s.encodeSession(sd)
	if err != nil {
		return "", time.Time{}, err
	}

	if err := s.doStoreCommit(ctx, sd.token, b, sd.expiry); err != nil {
		return "", time.Time{}, err
	}

	sd.status = Committed
	sd.cleaned = false

	return sd.token, sd.expiry, nil
}

// encodeSession encodes the session, including per-key expiry metadata when
// the configured Codec supports the KeyExpiryCodec extension.
func (s *SessionManager) encodeSession(sd *sessionData) ([]byte, error) {
	if c, ok := s.Codec.(KeyExpiryCodec); ok {
		return c.EncodeWithKeyExpiry(sd.deadline, sd.values, sd.keyExpiries)
	}
	return s.Codec.Encode(sd.deadline, sd.values)
}

// decodeSession decodes a session payload, returning the per-key expiry
// metadata when the configured Codec supports it. Payloads from older codecs
// or older data return a nil expiry map.
func (s *SessionManager) decodeSession(b []byte) (time.Time, map[string]interface{}, map[string]time.Time, error) {
	if c, ok := s.Codec.(KeyExpiryCodec); ok {
		return c.DecodeWithKeyExpiry(b)
	}
	deadline, values, err := s.Codec.Decode(b)
	return deadline, values, nil, err
}

// Destroy deletes the session data from the session store and sets the session
// status to Destroyed. Any further operations in the same request cycle will
// result in a new session being created.
//
// Destroy should only be called once per request cycle, and must be called
// before the response headers are written.
func (s *SessionManager) Destroy(ctx context.Context) error {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	err := s.doStoreDelete(ctx, sd.token)
	if err != nil {
		return err
	}

	sd.status = Destroyed

	// Reset everything else to defaults.
	sd.token = ""
	sd.deadline = s.now().Add(s.Lifetime).UTC()
	sd.expiry = sd.deadline
	for key := range sd.values {
		delete(sd.values, key)
	}
	for key := range sd.keyExpiries {
		delete(sd.keyExpiries, key)
	}
	sd.cleaned = false

	return nil
}

// Put adds a key and corresponding value to the session data. Any existing
// value for the key will be replaced. The session data status will be set to
// Modified.
//
// Values added with Put have no independent expiry: they live for the
// lifetime of the session (bounded by SessionManager.Lifetime and
// IdleTimeout). Use PutWithExpiry for a value such as a short-lived
// confirmation code that should expire before the session itself.
func (s *SessionManager) Put(ctx context.Context, key string, val interface{}) {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	sd.values[key] = val
	sd.status = Modified
	sd.mu.Unlock()
}

// PutWithExpiry adds a key and corresponding value to the session data with an
// independent expiry of ttl. Any existing value and expiry for the key will
// be replaced. The session data status will be set to Modified.
//
// The key remains visible to Get, Pop, Exists, Keys and Iterate until the
// fixed read point of a request reaches the absolute expiry time
// (the time captured when the session was loaded plus ttl). Once expired it
// is invisible everywhere and is lazily removed; the cleanup is persisted by
// LoadAndSave when the request finishes. The independent expiry does not
// change the session's absolute Deadline or store expiry, and ordinary Put
// values continue to follow the session lifecycle, so application state with
// different retention requirements can share one session.
//
// A ttl of zero or less records the key as already expired at the request's
// fixed read point.
func (s *SessionManager) PutWithExpiry(ctx context.Context, key string, val interface{}, ttl time.Duration) {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	sd.values[key] = val
	if sd.keyExpiries == nil {
		sd.keyExpiries = make(map[string]time.Time)
	}
	if ttl <= 0 {
		sd.keyExpiries[key] = sd.now
	} else {
		sd.keyExpiries[key] = sd.now.Add(ttl).UTC()
	}
	sd.status = Modified
}

// RemainingTTL returns the duration until the independent expiry of the value
// stored under key, measured against the fixed read point captured when the
// session was loaded for the current request. The boolean return value is
// false if the key does not exist, has no independent expiry (in which case
// its lifetime follows the session), or has already expired at the read
// point.
//
// The returned duration is stable for the whole request cycle, matching the
// visibility semantics of Get and the other accessors. Use KeyExpiresAt to
// obtain the absolute expiry time instead.
func (s *SessionManager) RemainingTTL(ctx context.Context, key string) (time.Duration, bool) {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	sd.purgeExpiredKeys()

	expiresAt, ok := sd.keyExpiries[key]
	if !ok {
		return 0, false
	}

	remaining := expiresAt.Sub(sd.now)
	if remaining <= 0 {
		return 0, false
	}
	return remaining, true
}

// KeyTTL is an alias for RemainingTTL, returning the time remaining until the
// independent expiry of the value stored under key at the request's fixed
// read point. See RemainingTTL for the full semantics.
func (s *SessionManager) KeyTTL(ctx context.Context, key string) (time.Duration, bool) {
	return s.RemainingTTL(ctx, key)
}

// TTL is an alias for RemainingTTL. See RemainingTTL for the full semantics.
func (s *SessionManager) TTL(ctx context.Context, key string) (time.Duration, bool) {
	return s.RemainingTTL(ctx, key)
}

// KeyExpiresAt returns the absolute time at which the value stored under key
// expires independently of the session. The boolean return value is false if
// the key does not exist, has no independent expiry, or has already expired at
// the request's fixed read point.
func (s *SessionManager) KeyExpiresAt(ctx context.Context, key string) (time.Time, bool) {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	sd.purgeExpiredKeys()

	expiresAt, ok := sd.keyExpiries[key]
	if !ok {
		return time.Time{}, false
	}
	if keyExpiredAt(expiresAt, sd.now) {
		return time.Time{}, false
	}
	return expiresAt, true
}

// Get returns the value for a given key from the session data. The return
// value has the type interface{} so will usually need to be type asserted
// before you can use it. For example:
//
//	foo, ok := session.Get(r, "foo").(string)
//	if !ok {
//		return errors.New("type assertion to string failed")
//	}
//
// Also see the GetString(), GetInt(), GetBytes() and other helper methods which
// wrap the type conversion for common types.
func (s *SessionManager) Get(ctx context.Context, key string) interface{} {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	sd.purgeExpiredKeys()

	return sd.values[key]
}

// Pop acts like a one-time Get. It returns the value for a given key from the
// session data and deletes the key and value from the session data. The
// session data status will be set to Modified. The return value has the type
// interface{} so will usually need to be type asserted before you can use it.
//
// A key whose independent expiry has passed is treated as absent: Pop returns
// nil and does not return the expired value.
func (s *SessionManager) Pop(ctx context.Context, key string) interface{} {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	sd.purgeExpiredKeys()

	val, exists := sd.values[key]
	if !exists {
		return nil
	}
	delete(sd.values, key)
	delete(sd.keyExpiries, key)
	sd.status = Modified

	return val
}

// Remove deletes the given key and corresponding value from the session data.
// The session data status will be set to Modified. If the key is not present
// this operation is a no-op.
func (s *SessionManager) Remove(ctx context.Context, key string) {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	_, exists := sd.values[key]
	if !exists {
		return
	}

	delete(sd.values, key)
	delete(sd.keyExpiries, key)
	sd.status = Modified
}

// Clear removes all data for the current session. The session token and
// lifetime are unaffected. If there is no data in the current session this is
// a no-op. Any per-key expiry metadata is removed along with the values.
func (s *SessionManager) Clear(ctx context.Context) error {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	if len(sd.values) == 0 && len(sd.keyExpiries) == 0 {
		return nil
	}

	for key := range sd.values {
		delete(sd.values, key)
	}
	for key := range sd.keyExpiries {
		delete(sd.keyExpiries, key)
	}
	sd.cleaned = false
	sd.status = Modified
	return nil
}

// Exists returns true if the given key is present in the session data and has
// not passed its independent expiry (if any) at the request's fixed read
// point.
func (s *SessionManager) Exists(ctx context.Context, key string) bool {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	sd.purgeExpiredKeys()

	_, exists := sd.values[key]
	return exists
}

// Keys returns a slice of all key names present in the session data, sorted
// alphabetically. Keys whose independent expiry has passed at the request's
// fixed read point are omitted. If the data contains no data then an empty
// slice will be returned.
func (s *SessionManager) Keys(ctx context.Context) []string {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	sd.purgeExpiredKeys()
	keys := make([]string, 0, len(sd.values))
	for key := range sd.values {
		keys = append(keys, key)
	}
	sd.mu.Unlock()

	sort.Strings(keys)
	return keys
}

// RenewToken updates the session data to have a new session token while
// retaining the current session data. The session lifetime is also reset and
// the session data status will be set to Modified.
//
// The old session token and accompanying data are deleted from the session store.
//
// To mitigate the risk of session fixation attacks, it's important that you call
// RenewToken before making any changes to privilege levels (e.g. login and
// logout operations). See https://github.com/OWASP/CheatSheetSeries/blob/master/cheatsheets/Session_Management_Cheat_Sheet.md#renew-the-session-id-after-any-privilege-level-change
// for additional information.
//
// RenewToken should only be called once per request cycle, and must be called
// before the response headers are written.
func (s *SessionManager) RenewToken(ctx context.Context) error {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	if sd.token != "" {
		err := s.doStoreDelete(ctx, sd.token)
		if err != nil {
			return err
		}
	}

	newToken, err := generateToken()
	if err != nil {
		return err
	}

	now := s.now()

	sd.token = newToken
	sd.deadline = now.Add(s.Lifetime).UTC()
	sd.expiry = sd.deadline
	if s.IdleTimeout > 0 {
		sd.expiry = minTime(sd.deadline, now.Add(s.IdleTimeout).UTC())
	}
	sd.status = Modified

	return nil
}

// MergeSession is used to merge in data from a different session in case strict
// session tokens are lost across an oauth or similar redirect flows. Use Clear()
// if no values of the new session are to be used.
func (s *SessionManager) MergeSession(ctx context.Context, token string) error {
	sd := s.getSessionDataFromContext(ctx)

	b, found, err := s.doStoreFind(ctx, token)
	if err != nil {
		return err
	} else if !found {
		return nil
	}

	deadline, values, keyExpiries, err := s.decodeSession(b)
	if err != nil {
		return err
	}

	sd.mu.Lock()
	defer sd.mu.Unlock()

	// If it is the same session, nothing needs to be done.
	if sd.token == token {
		return nil
	}

	if deadline.After(sd.deadline) {
		sd.deadline = deadline
	}

	for k, v := range values {
		sd.values[k] = v
	}
	if sd.keyExpiries == nil {
		sd.keyExpiries = make(map[string]time.Time)
	}
	for k, expiresAt := range keyExpiries {
		sd.keyExpiries[k] = expiresAt
	}

	// Drop per-key entries from the merged session that are already expired
	// at this request's fixed read point.
	sd.purgeExpiredKeys()

	sd.status = Modified
	return s.doStoreDelete(ctx, token)
}

// Status returns the current status of the session data.
func (s *SessionManager) Status(ctx context.Context) Status {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	return sd.status
}

// GetString returns the string value for a given key from the session data.
// The zero value for a string ("") is returned if the key does not exist or the
// value could not be type asserted to a string.
func (s *SessionManager) GetString(ctx context.Context, key string) string {
	val := s.Get(ctx, key)
	str, ok := val.(string)
	if !ok {
		return ""
	}
	return str
}

// GetBool returns the bool value for a given key from the session data. The
// zero value for a bool (false) is returned if the key does not exist or the
// value could not be type asserted to a bool.
func (s *SessionManager) GetBool(ctx context.Context, key string) bool {
	val := s.Get(ctx, key)
	b, ok := val.(bool)
	if !ok {
		return false
	}
	return b
}

// GetInt returns the int value for a given key from the session data. The
// zero value for an int (0) is returned if the key does not exist or the
// value could not be type asserted to an int.
func (s *SessionManager) GetInt(ctx context.Context, key string) int {
	val := s.Get(ctx, key)
	i, ok := val.(int)
	if !ok {
		return 0
	}
	return i
}

// GetInt64 returns the int64 value for a given key from the session data. The
// zero value for an int64 (0) is returned if the key does not exist or the
// value could not be type asserted to an int64.
func (s *SessionManager) GetInt64(ctx context.Context, key string) int64 {
	val := s.Get(ctx, key)
	i, ok := val.(int64)
	if !ok {
		return 0
	}
	return i
}

// GetInt32 returns the int value for a given key from the session data. The
// zero value for an int32 (0) is returned if the key does not exist or the
// value could not be type asserted to an int32.
func (s *SessionManager) GetInt32(ctx context.Context, key string) int32 {
	val := s.Get(ctx, key)
	i, ok := val.(int32)
	if !ok {
		return 0
	}
	return i
}

// GetFloat returns the float64 value for a given key from the session data. The
// zero value for an float64 (0) is returned if the key does not exist or the
// value could not be type asserted to a float64.
func (s *SessionManager) GetFloat(ctx context.Context, key string) float64 {
	val := s.Get(ctx, key)
	f, ok := val.(float64)
	if !ok {
		return 0
	}
	return f
}

// GetBytes returns the byte slice ([]byte) value for a given key from the session
// data. The zero value for a slice (nil) is returned if the key does not exist
// or could not be type asserted to []byte.
func (s *SessionManager) GetBytes(ctx context.Context, key string) []byte {
	val := s.Get(ctx, key)
	b, ok := val.([]byte)
	if !ok {
		return nil
	}
	return b
}

// GetTime returns the time.Time value for a given key from the session data. The
// zero value for a time.Time object is returned if the key does not exist or the
// value could not be type asserted to a time.Time. This can be tested with the
// time.IsZero() method.
func (s *SessionManager) GetTime(ctx context.Context, key string) time.Time {
	val := s.Get(ctx, key)
	t, ok := val.(time.Time)
	if !ok {
		return time.Time{}
	}
	return t
}

// PopString returns the string value for a given key and then deletes it from the
// session data. The session data status will be set to Modified. The zero
// value for a string ("") is returned if the key does not exist or the value
// could not be type asserted to a string.
func (s *SessionManager) PopString(ctx context.Context, key string) string {
	val := s.Pop(ctx, key)
	str, ok := val.(string)
	if !ok {
		return ""
	}
	return str
}

// PopBool returns the bool value for a given key and then deletes it from the
// session data. The session data status will be set to Modified. The zero
// value for a bool (false) is returned if the key does not exist or the value
// could not be type asserted to a bool.
func (s *SessionManager) PopBool(ctx context.Context, key string) bool {
	val := s.Pop(ctx, key)
	b, ok := val.(bool)
	if !ok {
		return false
	}
	return b
}

// PopInt returns the int value for a given key and then deletes it from the
// session data. The session data status will be set to Modified. The zero
// value for an int (0) is returned if the key does not exist or the value could
// not be type asserted to an int.
func (s *SessionManager) PopInt(ctx context.Context, key string) int {
	val := s.Pop(ctx, key)
	i, ok := val.(int)
	if !ok {
		return 0
	}
	return i
}

// PopFloat returns the float64 value for a given key and then deletes it from the
// session data. The session data status will be set to Modified. The zero
// value for an float64 (0) is returned if the key does not exist or the value
// could not be type asserted to a float64.
func (s *SessionManager) PopFloat(ctx context.Context, key string) float64 {
	val := s.Pop(ctx, key)
	f, ok := val.(float64)
	if !ok {
		return 0
	}
	return f
}

// PopBytes returns the byte slice ([]byte) value for a given key and then
// deletes it from the from the session data. The session data status will be
// set to Modified. The zero value for a slice (nil) is returned if the key does
// not exist or could not be type asserted to []byte.
func (s *SessionManager) PopBytes(ctx context.Context, key string) []byte {
	val := s.Pop(ctx, key)
	b, ok := val.([]byte)
	if !ok {
		return nil
	}
	return b
}

// PopTime returns the time.Time value for a given key and then deletes it from
// the session data. The session data status will be set to Modified. The zero
// value for a time.Time object is returned if the key does not exist or the
// value could not be type asserted to a time.Time.
func (s *SessionManager) PopTime(ctx context.Context, key string) time.Time {
	val := s.Pop(ctx, key)
	t, ok := val.(time.Time)
	if !ok {
		return time.Time{}
	}
	return t
}

// RememberMe controls whether the session cookie is persistent (i.e  whether it
// is retained after a user closes their browser). RememberMe only has an effect
// if you have set SessionManager.Cookie.Persist = false (the default is true) and
// you are using the standard LoadAndSave() middleware.
func (s *SessionManager) RememberMe(ctx context.Context, val bool) {
	s.Put(ctx, "__rememberMe", val)
}

// Iterate retrieves all active (i.e. not expired) sessions from the store and
// executes the provided function fn for each session. If the session store
// being used does not support iteration then Iterate will panic.
//
// Per-key expiry is applied using a single fixed read point for the whole
// iteration: keys whose independent expiry has passed at that instant are
// invisible to Get, Pop, Exists and Keys inside fn. Iterate does not write
// cleanup back to the store; cleanup persistence happens through
// LoadAndSave for individual requests.
func (s *SessionManager) Iterate(ctx context.Context, fn func(context.Context) error) error {
	allSessions, err := s.doStoreAll(ctx)
	if err != nil {
		return err
	}

	// One fixed read point for the entire enumeration.
	readAt := s.now()

	for token, b := range allSessions {
		sd := &sessionData{
			status:      Unmodified,
			token:       token,
			now:         readAt,
			values:      make(map[string]interface{}),
			keyExpiries: make(map[string]time.Time),
		}

		sd.deadline, sd.values, sd.keyExpiries, err = s.decodeSession(b)
		if err != nil {
			return err
		}
		if sd.values == nil {
			sd.values = make(map[string]interface{})
		}
		if sd.keyExpiries == nil {
			sd.keyExpiries = make(map[string]time.Time)
		}

		sd.mu.Lock()
		sd.purgeExpiredKeys()
		sd.mu.Unlock()

		ctx = s.addSessionDataToContext(ctx, sd)

		err = fn(ctx)
		if err != nil {
			return err
		}
	}

	return nil
}

// Deadline returns the 'absolute' expiry time for the session. Please note
// that if you are using an idle timeout, it is possible that a session will
// expire due to non-use before the returned deadline.
func (s *SessionManager) Deadline(ctx context.Context) time.Time {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	return sd.deadline
}

// SetDeadline updates the 'absolute' expiry time for the session. Please note
// that if you are using an idle timeout, it is possible that a session will
// expire due to non-use before the set deadline.
func (s *SessionManager) SetDeadline(ctx context.Context, expire time.Time) {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	sd.deadline = expire
	if s.IdleTimeout > 0 {
		sd.expiry = minTime(expire, s.now().Add(s.IdleTimeout).UTC())
	} else {
		sd.expiry = expire
	}
	sd.status = Modified
}

// Expiry returns the expiry time for the session. If you are not using an idle
// timeout, the value returned will be the same as calling the Deadline method.
func (s *SessionManager) Expiry(ctx context.Context) time.Time {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	return sd.expiry
}

// Token returns the session token. Please note that this will return the
// empty string "" if it is called before the session has been committed to
// the store.
func (s *SessionManager) Token(ctx context.Context) string {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	return sd.token
}

// SetToken changes the token for the session to a known value. Please take care
// when using this function to ensure that the token you are setting is an
// unguessable value from a trusted source. Most applications will not need to
// use this method.
func (s *SessionManager) SetToken(ctx context.Context, token string) {
	sd := s.getSessionDataFromContext(ctx)

	sd.mu.Lock()
	defer sd.mu.Unlock()

	sd.token = token
	sd.status = Modified
}

func (s *SessionManager) addSessionDataToContext(ctx context.Context, sd *sessionData) context.Context {
	return context.WithValue(ctx, s.ContextKey, sd)
}

func (s *SessionManager) getSessionDataFromContext(ctx context.Context) *sessionData {
	c, ok := ctx.Value(s.ContextKey).(*sessionData)
	if !ok {
		panic("scs: no session data in context")
	}
	return c
}

func generateToken() (string, error) {
	b := make([]byte, 32)
	_, err := rand.Read(b)
	if err != nil {
		return "", err
	}
	return base64.RawURLEncoding.EncodeToString(b), nil
}

func hashToken(token string) string {
	hash := sha256.Sum256([]byte(token))
	return base64.RawURLEncoding.EncodeToString(hash[:])
}

type contextKey string

var (
	contextKeyID      uint64
	contextKeyIDMutex = &sync.Mutex{}
)

func generateContextKey() contextKey {
	contextKeyIDMutex.Lock()
	defer contextKeyIDMutex.Unlock()
	atomic.AddUint64(&contextKeyID, 1)
	return contextKey(fmt.Sprintf("session.%d", contextKeyID))
}

func (s *SessionManager) doStoreDelete(ctx context.Context, token string) (err error) {
	if s.HashTokenInStore {
		token = hashToken(token)
	}
	c, ok := s.Store.(interface {
		DeleteCtx(context.Context, string) error
	})
	if ok {
		return c.DeleteCtx(ctx, token)
	}
	return s.Store.Delete(token)
}

func (s *SessionManager) doStoreFind(ctx context.Context, token string) (b []byte, found bool, err error) {
	if s.HashTokenInStore {
		token = hashToken(token)
	}
	c, ok := s.Store.(interface {
		FindCtx(context.Context, string) ([]byte, bool, error)
	})
	if ok {
		return c.FindCtx(ctx, token)
	}
	return s.Store.Find(token)
}

func (s *SessionManager) doStoreCommit(ctx context.Context, token string, b []byte, expiry time.Time) (err error) {
	if s.HashTokenInStore {
		token = hashToken(token)
	}
	c, ok := s.Store.(interface {
		CommitCtx(context.Context, string, []byte, time.Time) error
	})
	if ok {
		return c.CommitCtx(ctx, token, b, expiry)
	}
	return s.Store.Commit(token, b, expiry)
}

func (s *SessionManager) doStoreAll(ctx context.Context) (map[string][]byte, error) {
	cs, ok := s.Store.(IterableCtxStore)
	if ok {
		return cs.AllCtx(ctx)
	}

	is, ok := s.Store.(IterableStore)
	if ok {
		return is.All()
	}

	panic(fmt.Sprintf("type %T does not support iteration", s.Store))
}
