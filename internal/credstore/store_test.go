package credstore

import (
	"strings"
	"sync"
	"testing"
	"time"
)

func testStore(t *testing.T) (*Store, *FakeClock) {
	t.Helper()
	epoch := time.Date(2026, 12, 5, 9, 0, 0, 0, time.UTC)
	return NewControlled(30*time.Second, 5*time.Second, epoch)
}

func mustIssue(t *testing.T, s *Store, action, resource string) *IssueResult {
	t.Helper()
	res, err := s.Issue(action, resource)
	if err != nil {
		t.Fatalf("issue: %v", err)
	}
	return res
}

func TestIssueStoresOnlyDigestAndTokenIsUnguessable(t *testing.T) {
	s, _ := testStore(t)
	r1 := mustIssue(t, s, "read", "doc-1")
	r2 := mustIssue(t, s, "read", "doc-1")
	if r1.Token == r2.Token {
		t.Fatal("two issued tokens must differ")
	}
	if len(r1.Token) < 40 {
		t.Fatalf("token too short: %d", len(r1.Token))
	}
	snap := s.Snapshot()
	for _, c := range snap.Credentials {
		if strings.Contains(c.Action+c.Resource+c.Status, r1.Token) {
			t.Fatal("raw token leaked into credential view")
		}
	}
	for _, ev := range snap.Log {
		for k, v := range ev.Fields {
			if strings.Contains(k, r1.Token) || strings.Contains(toText(v), r1.Token) {
				t.Fatalf("raw token leaked into log field %s", k)
			}
		}
	}
}

func toText(v any) string {
	if s, ok := v.(string); ok {
		return s
	}
	return ""
}

func TestNormalFlowAndIdempotentRetry(t *testing.T) {
	s, clock := testStore(t)
	iss := mustIssue(t, s, "read", "doc-1")

	view, apierr := s.Reserve(iss.Token, "read", "doc-1", "req-1")
	if apierr != nil {
		t.Fatalf("reserve: %v", apierr)
	}
	if view.Status != StatusReserved || view.RequestID != "req-1" {
		t.Fatalf("unexpected view: %+v", view)
	}

	// Replaying the same request before commit returns the same reservation.
	view2, apierr := s.Reserve(iss.Token, "read", "doc-1", "req-1")
	if apierr != nil || view2.RequestID != "req-1" {
		t.Fatalf("reserve replay: %+v %v", view2, apierr)
	}

	res, apierr := s.Commit(iss.Token, "req-1")
	if apierr != nil {
		t.Fatalf("commit: %v", apierr)
	}
	if res.EffectSeq != 1 {
		t.Fatalf("first effect seq = %d, want 1", res.EffectSeq)
	}

	// Response lost: retry with the same request id must return the same
	// result and must not add a second ledger entry.
	retry, apierr := s.Commit(iss.Token, "req-1")
	if apierr != nil {
		t.Fatalf("commit retry: %v", apierr)
	}
	if retry.EffectSeq != res.EffectSeq || retry.CommittedAt != res.CommittedAt {
		t.Fatalf("retry returned a different result: %+v vs %+v", retry, res)
	}
	if s.Snapshot().Effects != 1 {
		t.Fatal("retry produced a second effect")
	}
	clock.Advance(time.Second) // keep clock referenced; time only moves explicitly
}

func TestConcurrentReservationsOnlyOneSucceeds(t *testing.T) {
	s, _ := testStore(t)
	iss := mustIssue(t, s, "read", "doc-1")
	s.HoldGate(GateReserve)

	var wg sync.WaitGroup
	results := make([]*APIError, 2)
	for i, req := range []string{"req-A", "req-B"} {
		wg.Add(1)
		go func(idx int, requestID string) {
			defer wg.Done()
			_, results[idx] = s.Reserve(iss.Token, "read", "doc-1", requestID)
		}(i, req)
	}
	waitBlocked(t, s, GateReserve, 2)
	s.ReleaseGate(GateReserve)
	wg.Wait()

	ok, conflict := 0, 0
	for _, e := range results {
		switch {
		case e == nil:
			ok++
		case e.Code == CodeReservationConflict:
			conflict++
		default:
			t.Fatalf("unexpected error: %v", e)
		}
	}
	if ok != 1 || conflict != 1 {
		t.Fatalf("want exactly 1 success and 1 conflict, got %d ok %d conflict", ok, conflict)
	}
	if s.Snapshot().Effects != 0 {
		t.Fatal("no effect may exist before commit")
	}
}

func TestActionAndResourceAreValidated(t *testing.T) {
	s, _ := testStore(t)
	iss := mustIssue(t, s, "read", "doc-1")

	_, apierr := s.Reserve(iss.Token, "write", "doc-1", "req-1")
	if apierr == nil || apierr.Code != CodeNotAuthorized {
		t.Fatalf("wrong action must be rejected, got %v", apierr)
	}
	if strings.Contains(apierr.Message, "doc-1") {
		t.Fatal("error must not disclose resource details")
	}
	_, apierr = s.Reserve(iss.Token, "read", "doc-2", "req-1")
	if apierr == nil || apierr.Code != CodeNotAuthorized {
		t.Fatalf("wrong resource must be rejected, got %v", apierr)
	}
	// Credential must remain usable for the authorized action/resource.
	if _, apierr = s.Reserve(iss.Token, "read", "doc-1", "req-1"); apierr != nil {
		t.Fatalf("authorized reserve failed: %v", apierr)
	}
}

func TestRevokeBeforeCommitProducesNoEffect(t *testing.T) {
	s, _ := testStore(t)
	iss := mustIssue(t, s, "read", "doc-1")
	if _, apierr := s.Reserve(iss.Token, "read", "doc-1", "req-1"); apierr != nil {
		t.Fatal(apierr)
	}
	if _, apierr := s.Revoke(iss.ID, "admin decision"); apierr != nil {
		t.Fatal(apierr)
	}
	_, apierr := s.Commit(iss.Token, "req-1")
	if apierr == nil || apierr.Code != CodeCredentialRevoked {
		t.Fatalf("commit after revoke must fail revoked, got %v", apierr)
	}
	if s.Snapshot().Effects != 0 {
		t.Fatal("revoke-before-commit must produce no ledger effect")
	}
	// A fresh reserve on the revoked credential is refused too.
	if _, apierr = s.Reserve(iss.Token, "read", "doc-1", "req-2"); apierr == nil ||
		apierr.Code != CodeCredentialRevoked {
		t.Fatalf("reserve on revoked credential must fail, got %v", apierr)
	}
}

func TestCommitBeforeRevokeKeepsResult(t *testing.T) {
	s, _ := testStore(t)
	iss := mustIssue(t, s, "read", "doc-1")
	if _, apierr := s.Reserve(iss.Token, "read", "doc-1", "req-1"); apierr != nil {
		t.Fatal(apierr)
	}
	res, apierr := s.Commit(iss.Token, "req-1")
	if apierr != nil {
		t.Fatal(apierr)
	}
	view, apierr := s.Revoke(iss.ID, "late revoke")
	if apierr != nil {
		t.Fatal(apierr)
	}
	if view.Status != StatusConsumed {
		t.Fatalf("late revoke must not change consumed status, got %s", view.Status)
	}
	// The completed result is still returned to retries of the same request.
	retry, apierr := s.Commit(iss.Token, "req-1")
	if apierr != nil || retry.EffectSeq != res.EffectSeq {
		t.Fatalf("original result must survive revoke: %+v %v", retry, apierr)
	}
	if s.Snapshot().Effects != 1 {
		t.Fatal("effect count must stay 1")
	}
}

func TestReservationTTLReleasesAndLateRequestCannotStealNewOne(t *testing.T) {
	s, clock := testStore(t)
	iss := mustIssue(t, s, "read", "doc-1")
	if _, apierr := s.Reserve(iss.Token, "read", "doc-1", "req-old"); apierr != nil {
		t.Fatal(apierr)
	}
	clock.Advance(31 * time.Second) // past the 30s TTL

	// A different request takes a fresh reservation after expiry.
	if _, apierr := s.Reserve(iss.Token, "read", "doc-1", "req-new"); apierr != nil {
		t.Fatalf("new reservation after TTL: %v", apierr)
	}
	// The old request arrives late: it cannot commit against the new hold.
	if _, apierr := s.Commit(iss.Token, "req-old"); apierr == nil ||
		apierr.Code != CodeReservationLost {
		t.Fatalf("late old request must not consume the new reservation, got %v", apierr)
	}
	// The new holder commits normally, producing exactly one effect.
	if _, apierr := s.Commit(iss.Token, "req-new"); apierr != nil {
		t.Fatalf("new holder commit: %v", apierr)
	}
	if s.Snapshot().Effects != 1 {
		t.Fatal("exactly one effect expected")
	}
}

func TestUnknownTokenErrorDisclosesNoResourceDetails(t *testing.T) {
	s, _ := testStore(t)
	_, apierr := s.Reserve("oct1_not-a-real-token", "read", "doc-secret", "req-1")
	if apierr == nil || apierr.Code != CodeInvalidCredential {
		t.Fatalf("unknown token must be rejected generically, got %v", apierr)
	}
	for _, banned := range []string{"doc-secret", "write", "delete"} {
		if strings.Contains(apierr.Message, banned) {
			t.Fatalf("error leaks resource detail %q: %s", banned, apierr.Message)
		}
	}
}

func TestCommitGateOrdersRevokeAndCommitDeterministically(t *testing.T) {
	s, _ := testStore(t)
	iss := mustIssue(t, s, "read", "doc-1")
	if _, apierr := s.Reserve(iss.Token, "read", "doc-1", "req-1"); apierr != nil {
		t.Fatal(apierr)
	}
	s.HoldGate(GateCommit)

	done := make(chan *APIError, 1)
	go func() {
		_, e := s.Commit(iss.Token, "req-1")
		done <- e
	}()
	waitBlocked(t, s, GateCommit, 1)

	// Revoke lands while the commit is paused at the gate, i.e. revoke first.
	if _, apierr := s.Revoke(iss.ID, "race"); apierr != nil {
		t.Fatal(apierr)
	}
	s.ReleaseGate(GateCommit)
	if e := <-done; e == nil || e.Code != CodeCredentialRevoked {
		t.Fatalf("paused commit after revoke must be refused, got %v", e)
	}
	if s.Snapshot().Effects != 0 {
		t.Fatal("no effect allowed when revoke wins")
	}
}

func TestConsumedCredentialRejectsDifferentRequest(t *testing.T) {
	s, _ := testStore(t)
	iss := mustIssue(t, s, "read", "doc-1")
	if _, e := s.Reserve(iss.Token, "read", "doc-1", "req-1"); e != nil {
		t.Fatal(e)
	}
	if _, e := s.Commit(iss.Token, "req-1"); e != nil {
		t.Fatal(e)
	}
	if _, e := s.Reserve(iss.Token, "read", "doc-1", "req-2"); e == nil ||
		e.Code != CodeCredentialExhausted {
		t.Fatalf("second request on consumed credential must fail, got %v", e)
	}
}

func waitBlocked(t *testing.T, s *Store, gate string, want int) {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		_, blocked := s.gates.Status(gate)
		if blocked >= want {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("timed out waiting for %d blocked requests at gate %s", want, gate)
}
