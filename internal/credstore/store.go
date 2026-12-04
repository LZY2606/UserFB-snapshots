package credstore

import (
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"fmt"
	"sync"
	"time"
)

// Credential lifecycle states. Every transition between these states happens
// while Store.mu is held: reserve, commit, revoke and TTL expiry all share
// that one serialized mechanism, so they can never interleave.
const (
	StatusActive   = "active"
	StatusReserved = "reserved"
	StatusConsumed = "consumed"
	StatusRevoked  = "revoked"
)

// Logger is the minimal logging surface. Implementations must never receive a
// raw credential token: the store only ever logs public ids, digests and
// request ids.
type Logger interface {
	Log(event string, fields map[string]any)
}

type discardLogger struct{}

func (discardLogger) Log(string, map[string]any) {}

// MemoryLog records events in process for tests and the stdio driver. It also
// lets tests assert that no raw token ever reaches a log line.
type MemoryLog struct {
	mu     sync.Mutex
	events []LogEvent
}

type LogEvent struct {
	Event  string         `json:"event"`
	Fields map[string]any `json:"fields"`
}

func (l *MemoryLog) Log(event string, fields map[string]any) {
	l.mu.Lock()
	defer l.mu.Unlock()
	cp := make(map[string]any, len(fields))
	for k, v := range fields {
		cp[k] = v
	}
	l.events = append(l.events, LogEvent{Event: event, Fields: cp})
}

func (l *MemoryLog) Events() []LogEvent {
	l.mu.Lock()
	defer l.mu.Unlock()
	out := make([]LogEvent, len(l.events))
	copy(out, l.events)
	return out
}

// CredentialView is the safe projection of a credential for API responses.
// It never contains the raw token or its digest.
type CredentialView struct {
	ID                string `json:"id"`
	Action            string `json:"action"`
	Resource          string `json:"resource"`
	Status            string `json:"status"`
	RequestID         string `json:"requestId,omitempty"`
	ReservedUntil     string `json:"reservedUntil,omitempty"`
	ConsumedRequestID string `json:"consumedRequestId,omitempty"`
	EffectSeq         int64  `json:"effectSeq,omitempty"`
	RevokedAt         string `json:"revokedAt,omitempty"`
	RevokeReason      string `json:"revokeReason,omitempty"`
}

// OperationResult is the committed effect. It is stored and replayed on any
// retry carrying the same request id, so a lost response is harmless.
type OperationResult struct {
	RequestID    string `json:"requestId"`
	CredentialID string `json:"credentialId"`
	Action       string `json:"action"`
	Resource     string `json:"resource"`
	EffectSeq    int64  `json:"effectSeq"`
	CommittedAt  string `json:"committedAt"`
	Output       string `json:"output"`
}

// LedgerEntry is one recorded effect. Entries are only appended at the atomic
// commit point, inside the same critical section that consumes the credential.
type LedgerEntry struct {
	Seq          int64     `json:"seq"`
	CredentialID string    `json:"credentialId"`
	RequestID    string    `json:"requestId"`
	Action       string    `json:"action"`
	Resource     string    `json:"resource"`
	At           time.Time `json:"-"`
	AtRFC3339    string    `json:"at"`
	Output       string    `json:"output"`
}

type IssueResult struct {
	ID       string `json:"id"`
	Token    string `json:"token"` // raw token, returned exactly once, never stored
	Action   string `json:"action"`
	Resource string `json:"resource"`
	Digest   string `json:"digest"`
	IssuedAt string `json:"issuedAt"`
}

type reservation struct {
	RequestID string
	Since     time.Time
	ExpiresAt time.Time
}

type credential struct {
	id       string
	digest   string
	action   string
	resource string
	status   string
	issuedAt time.Time

	holder         *reservation
	consumedReq    string
	consumedAt     time.Time
	consumedResult *OperationResult
	revokedAt      time.Time
	revokeReason   string
}

type Store struct {
	mu          sync.Mutex // the single serialized state-transition mechanism
	clock       Clock
	fakeClock   *FakeClock // non-nil only when the clock is controllable
	gates       *Gates
	ttl         time.Duration
	gateTimeout time.Duration
	logger      Logger

	creds       map[string]*credential
	digestIndex map[string]string
	ledger      []LedgerEntry
	ledgerSeq   int64
}

// New builds a store driven by clock. gateTimeout bounds how long a request
// may wait at a pause point; <= 0 means wait until released.
func New(clock Clock, gates *Gates, ttl, gateTimeout time.Duration, logger Logger) *Store {
	if logger == nil {
		logger = discardLogger{}
	}
	if gates == nil {
		gates = NewGates()
	}
	return &Store{
		clock:       clock,
		gates:       gates,
		ttl:         ttl,
		gateTimeout: gateTimeout,
		logger:      logger,
		creds:       map[string]*credential{},
		digestIndex: map[string]string{},
	}
}

// NewControlled builds a store with a fake clock, for deterministic demos and
// checks. The returned clock only moves when Advance is called.
func NewControlled(ttl time.Duration, gateTimeout time.Duration, start time.Time) (*Store, *FakeClock) {
	fc := NewFakeClock(start)
	s := New(fc, NewGates(), ttl, gateTimeout, &MemoryLog{})
	s.fakeClock = fc
	return s, fc
}

func digestToken(token string) string {
	sum := sha256.Sum256([]byte(token))
	return hex.EncodeToString(sum[:])
}

func randomToken() (string, error) {
	b := make([]byte, 32) // 256 bits: unguessable, single-use
	if _, err := rand.Read(b); err != nil {
		return "", err
	}
	return "oct1_" + base64.RawURLEncoding.EncodeToString(b), nil
}

func randomID() (string, error) {
	b := make([]byte, 8)
	if _, err := rand.Read(b); err != nil {
		return "", err
	}
	return "cred_" + hex.EncodeToString(b), nil
}

// Issue mints a one-time credential binding one action on one resource. The
// server keeps only the SHA-256 digest; the raw token is returned once.
func (s *Store) Issue(action, resource string) (*IssueResult, error) {
	if action == "" || resource == "" {
		return nil, apiErr(CodeBadRequest, "action and resource are required")
	}
	now := s.clock.Now()
	token, err := randomToken()
	if err != nil {
		return nil, err
	}
	id, err := randomID()
	if err != nil {
		return nil, err
	}
	digest := digestToken(token)

	s.mu.Lock()
	defer s.mu.Unlock()
	if _, exists := s.digestIndex[digest]; exists {
		return nil, fmt.Errorf("credential digest collision; retry issuance")
	}
	c := &credential{
		id:       id,
		digest:   digest,
		action:   action,
		resource: resource,
		status:   StatusActive,
		issuedAt: now,
	}
	s.creds[id] = c
	s.digestIndex[digest] = id
	s.logLocked("credential.issued", map[string]any{
		"credential_id": id,
		"digest":        digest,
		"action":        action,
		"resource":      resource,
	})
	return &IssueResult{
		ID:       id,
		Token:    token,
		Action:   action,
		Resource: resource,
		Digest:   digest,
		IssuedAt: now.UTC().Format(time.RFC3339Nano),
	}, nil
}

// Reserve validates action/resource and then binds the credential to a request
// id. Repeating the same request id returns the same reservation; a different
// concurrent request is rejected while the reservation is live.
func (s *Store) Reserve(token, action, resource, requestID string) (*CredentialView, *APIError) {
	if token == "" || action == "" || resource == "" || requestID == "" {
		return nil, apiErr(CodeBadRequest, "credential, action, resource and requestId are required")
	}
	// Pause point: validation of the request shape happens first, then the
	// request blocks here until the demo releases it, before the serialized
	// reservation transition runs.
	if err := s.gates.wait(GateReserve, s.gateTimeout); err != nil {
		return nil, apiErr(CodeGateTimeout, "request paused at reserve point timed out")
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	now := s.clock.Now()
	s.sweepExpiredLocked(now)

	c, apierr := s.lookupByTokenLocked(token)
	if apierr != nil {
		return nil, apierr
	}
	switch c.status {
	case StatusRevoked:
		return nil, apiErr(CodeCredentialRevoked, "the credential has been revoked")
	case StatusConsumed:
		if c.consumedReq == requestID {
			s.logLocked("reserve.idempotent", map[string]any{
				"credential_id": c.id, "request_id": requestID,
			})
			return s.viewLocked(c), nil
		}
		return nil, apiErr(CodeCredentialExhausted, "the credential has already been consumed")
	case StatusReserved:
		if c.holder != nil && c.holder.RequestID == requestID {
			s.logLocked("reserve.replayed", map[string]any{
				"credential_id": c.id, "request_id": requestID,
			})
			return s.viewLocked(c), nil
		}
		// sweepExpiredLocked already frees expired holders, so reaching here
		// means a live reservation belongs to another request.
		return nil, apiErr(CodeReservationConflict, "the credential is reserved by another request")
	case StatusActive:
		if c.action != action || c.resource != resource {
			// Generic wording: do not echo the expected or requested resource.
			return nil, apiErr(CodeNotAuthorized, "the credential does not authorize that action on that resource")
		}
		c.holder = &reservation{
			RequestID: requestID,
			Since:     now,
			ExpiresAt: now.Add(s.ttl),
		}
		c.status = StatusReserved
		s.logLocked("reservation.held", map[string]any{
			"credential_id": c.id,
			"request_id":    requestID,
			"reserve_until": c.holder.ExpiresAt.UTC().Format(time.RFC3339Nano),
		})
		return s.viewLocked(c), nil
	default:
		return nil, apiErr(CodeBadRequest, "invalid credential state")
	}
}

// Commit atomically consumes a reservation and appends the effect ledger
// entry. A retry with the same request id returns the stored result without
// producing a second effect.
func (s *Store) Commit(token, requestID string) (*OperationResult, *APIError) {
	if token == "" || requestID == "" {
		return nil, apiErr(CodeBadRequest, "credential and requestId are required")
	}
	// Pause point: the simulated operation has finished client-side and the
	// request blocks here, just before the atomic commit, so a revoke can be
	// deterministically ordered against it.
	if err := s.gates.wait(GateCommit, s.gateTimeout); err != nil {
		return nil, apiErr(CodeGateTimeout, "request paused at commit point timed out")
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	now := s.clock.Now()
	s.sweepExpiredLocked(now)

	c, apierr := s.lookupByTokenLocked(token)
	if apierr != nil {
		return nil, apierr
	}
	switch c.status {
	case StatusRevoked:
		s.logLocked("commit.denied_revoked", map[string]any{
			"credential_id": c.id, "request_id": requestID,
		})
		return nil, apiErr(CodeCredentialRevoked, "the credential has been revoked before commit")
	case StatusConsumed:
		if c.consumedReq == requestID && c.consumedResult != nil {
			s.logLocked("commit.replayed", map[string]any{
				"credential_id": c.id,
				"request_id":    requestID,
				"effect_seq":    c.consumedResult.EffectSeq,
			})
			// Defensive copy so callers cannot mutate stored state.
			r := *c.consumedResult
			return &r, nil
		}
		return nil, apiErr(CodeCredentialExhausted, "the credential has already been consumed by another request")
	case StatusReserved:
		if c.holder == nil || c.holder.RequestID != requestID {
			s.logLocked("commit.lost_reservation", map[string]any{
				"credential_id": c.id, "request_id": requestID,
			})
			return nil, apiErr(CodeReservationLost, "the reservation is no longer held by this request")
		}
		// Atomic commit: consume credential and append the ledger entry in the
		// same critical section, so either both happen or neither does.
		s.ledgerSeq++
		entry := LedgerEntry{
			Seq:          s.ledgerSeq,
			CredentialID: c.id,
			RequestID:    requestID,
			Action:       c.action,
			Resource:     c.resource,
			At:           now,
			AtRFC3339:    now.UTC().Format(time.RFC3339Nano),
			Output:       fmt.Sprintf("action %q applied on resource %q", c.action, c.resource),
		}
		s.ledger = append(s.ledger, entry)
		result := &OperationResult{
			RequestID:    requestID,
			CredentialID: c.id,
			Action:       c.action,
			Resource:     c.resource,
			EffectSeq:    entry.Seq,
			CommittedAt:  entry.AtRFC3339,
			Output:       entry.Output,
		}
		c.status = StatusConsumed
		c.holder = nil
		c.consumedReq = requestID
		c.consumedAt = now
		c.consumedResult = result
		s.logLocked("credential.consumed", map[string]any{
			"credential_id": c.id,
			"request_id":    requestID,
			"effect_seq":    entry.Seq,
		})
		rr := *result
		return &rr, nil
	case StatusActive:
		// No live reservation: it was never made or it expired and was swept.
		s.logLocked("commit.without_reservation", map[string]any{
			"credential_id": c.id, "request_id": requestID,
		})
		return nil, apiErr(CodeReservationExpired, "no active reservation exists for this request")
	default:
		return nil, apiErr(CodeBadRequest, "invalid credential state")
	}
}

// Revoke cancels a credential by its public id. A revoke that lands before
// commit makes the later commit produce no effect; a revoke after commit
// leaves the completed result and ledger entry untouched.
func (s *Store) Revoke(credentialID, reason string) (*CredentialView, *APIError) {
	if credentialID == "" {
		return nil, apiErr(CodeBadRequest, "credential id is required")
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	c, ok := s.creds[credentialID]
	if !ok {
		return nil, apiErr(CodeUnknownRequest, "unknown credential id")
	}
	now := s.clock.Now()
	switch c.status {
	case StatusConsumed:
		s.logLocked("revoke.after_consume", map[string]any{
			"credential_id": c.id,
			"request_id":    c.consumedReq,
			"effect_seq":    c.consumedResult.EffectSeq,
		})
	case StatusRevoked:
		// Idempotent admin action.
	default:
		c.status = StatusRevoked
		c.holder = nil
		c.revokedAt = now
		c.revokeReason = reason
		s.logLocked("credential.revoked", map[string]any{
			"credential_id": c.id,
			"reason":        reason,
		})
	}
	return s.viewLocked(c), nil
}

// Lookup returns the safe projection of a credential by id (admin/UI use).
func (s *Store) Lookup(credentialID string) (*CredentialView, *APIError) {
	s.mu.Lock()
	defer s.mu.Unlock()
	c, ok := s.creds[credentialID]
	if !ok {
		return nil, apiErr(CodeUnknownRequest, "unknown credential id")
	}
	return s.viewLocked(c), nil
}

// Snapshot is the full admin dashboard state. It contains no raw tokens.
type Snapshot struct {
	Now         string                    `json:"now"`
	Effects     int                       `json:"effects"`
	Credentials []CredentialView          `json:"credentials"`
	Ledger      []LedgerEntry             `json:"ledger"`
	Gates       map[string]GateStatusView `json:"gates"`
	Log         []LogEvent                `json:"log"`
}

type GateStatusView struct {
	Held    bool `json:"held"`
	Blocked int  `json:"blocked"`
}

func (s *Store) Snapshot() Snapshot {
	s.mu.Lock()
	views := make([]CredentialView, 0, len(s.creds))
	for _, c := range s.creds {
		views = append(views, *s.viewLocked(c))
	}
	ledger := make([]LedgerEntry, len(s.ledger))
	copy(ledger, s.ledger)
	effects := len(s.ledger)
	now := s.clock.Now().UTC().Format(time.RFC3339Nano)
	s.mu.Unlock()

	gates := map[string]GateStatusView{}
	for _, name := range []string{GateReserve, GateCommit} {
		held, blocked := s.gates.Status(name)
		gates[name] = GateStatusView{Held: held, Blocked: blocked}
	}
	var events []LogEvent
	if ml, ok := s.logger.(*MemoryLog); ok {
		events = ml.Events()
	}
	return Snapshot{
		Now:         now,
		Effects:     effects,
		Credentials: views,
		Ledger:      ledger,
		Gates:       gates,
		Log:         events,
	}
}

// Advance moves the controlled clock. Expired reservations are swept lazily
// on the next serialized request, so advancing itself needs no extra timer.
func (s *Store) Advance(d time.Duration) (string, *APIError) {
	if s.fakeClock == nil {
		return "", apiErr(CodeClockNotControllable, "this deployment uses the real wall clock")
	}
	t := s.fakeClock.Advance(d)
	return t.UTC().Format(time.RFC3339Nano), nil
}

// Gate passthroughs so frontends do not need the Gates object directly.
func (s *Store) HoldGate(name string)    { s.gates.Hold(name) }
func (s *Store) ReleaseGate(name string) { s.gates.Release(name) }

func (s *Store) TTL() time.Duration { return s.ttl }

// sweepExpiredLocked releases reservations whose TTL elapsed. Caller holds mu.
func (s *Store) sweepExpiredLocked(now time.Time) {
	for _, c := range s.creds {
		if c.status == StatusReserved && c.holder != nil && !now.Before(c.holder.ExpiresAt) {
			s.logLocked("reservation.expired", map[string]any{
				"credential_id": c.id,
				"request_id":    c.holder.RequestID,
			})
			c.status = StatusActive
			c.holder = nil
		}
	}
}

func (s *Store) lookupByTokenLocked(token string) (*credential, *APIError) {
	id, ok := s.digestIndex[digestToken(token)]
	if !ok {
		// Same generic response for unknown token regardless of resource.
		return nil, apiErr(CodeInvalidCredential, "the presented credential is invalid")
	}
	return s.creds[id], nil
}

func (s *Store) viewLocked(c *credential) *CredentialView {
	v := &CredentialView{
		ID:       c.id,
		Action:   c.action,
		Resource: c.resource,
		Status:   c.status,
	}
	if c.holder != nil {
		v.RequestID = c.holder.RequestID
		v.ReservedUntil = c.holder.ExpiresAt.UTC().Format(time.RFC3339Nano)
	}
	if c.status == StatusConsumed {
		v.ConsumedRequestID = c.consumedReq
		if c.consumedResult != nil {
			v.EffectSeq = c.consumedResult.EffectSeq
		}
	}
	if c.status == StatusRevoked {
		v.RevokedAt = c.revokedAt.UTC().Format(time.RFC3339Nano)
		v.RevokeReason = c.revokeReason
	}
	return v
}

func (s *Store) logLocked(event string, fields map[string]any) {
	s.logger.Log(event, fields)
}
