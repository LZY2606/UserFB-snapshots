package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"onetimecred/internal/credstore"
)

func newTestServer(t *testing.T) (*server, *http.ServeMux) {
	t.Helper()
	store, _ := credstore.NewControlled(30*time.Second, 0,
		time.Date(2026, 12, 5, 9, 0, 0, 0, time.UTC))
	s := &server{store: store, controlled: true}
	return s, s.mux()
}

func doJSON(t *testing.T, mux *http.ServeMux, method, path string, body any) *httptest.ResponseRecorder {
	t.Helper()
	var buf bytes.Buffer
	if body != nil {
		if err := json.NewEncoder(&buf).Encode(body); err != nil {
			t.Fatal(err)
		}
	}
	req := httptest.NewRequest(method, path, &buf)
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	return rec
}

func decodeBody(t *testing.T, rec *httptest.ResponseRecorder) map[string]any {
	t.Helper()
	out := map[string]any{}
	if rec.Body.Len() == 0 {
		return out
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &out); err != nil {
		t.Fatalf("response is not json: %v\nbody=%s", err, rec.Body.String())
	}
	return out
}

func TestHTTPHealthzAndMode(t *testing.T) {
	_, mux := newTestServer(t)
	rec := doJSON(t, mux, "GET", "/api/healthz", nil)
	if rec.Code != 200 {
		t.Fatalf("healthz status = %d", rec.Code)
	}
	body := decodeBody(t, rec)
	if body["mode"] != "controlled" || body["controlled"] != true {
		t.Fatalf("unexpected healthz body: %v", body)
	}
}

func TestHTTPEmbeddedUI(t *testing.T) {
	_, mux := newTestServer(t)
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest("GET", "/", nil))
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), "一次性") {
		t.Fatalf("embedded index page not served: code=%d", rec.Code)
	}
	js := httptest.NewRecorder()
	mux.ServeHTTP(js, httptest.NewRequest("GET", "/app.js", nil))
	if js.Code != 200 || !strings.Contains(js.Body.String(), "addEventListener") {
		t.Fatalf("embedded app.js not served: code=%d", js.Code)
	}
}

func TestHTTPIssueReserveCommitRetryFlow(t *testing.T) {
	_, mux := newTestServer(t)

	issue := doJSON(t, mux, "POST", "/api/admin/issue", map[string]string{
		"action": "read", "resource": "doc-42",
	})
	if issue.Code != http.StatusCreated {
		t.Fatalf("issue status = %d body=%s", issue.Code, issue.Body.String())
	}
	iss := decodeBody(t, issue)
	token, _ := iss["token"].(string)
	id, _ := iss["id"].(string)
	if token == "" || id == "" {
		t.Fatal("issue response missing token/id")
	}

	reserve := doJSON(t, mux, "POST", "/api/reserve", map[string]string{
		"token": token, "action": "read", "resource": "doc-42", "requestId": "r1",
	})
	if reserve.Code != 200 {
		t.Fatalf("reserve status = %d body=%s", reserve.Code, reserve.Body.String())
	}
	if got := decodeBody(t, reserve)["status"]; got != "reserved" {
		t.Fatalf("reserve status field = %v", got)
	}

	commit := doJSON(t, mux, "POST", "/api/commit", map[string]string{
		"token": token, "requestId": "r1",
	})
	if commit.Code != 200 {
		t.Fatalf("commit status = %d body=%s", commit.Code, commit.Body.String())
	}
	first := decodeBody(t, commit)

	retry := doJSON(t, mux, "POST", "/api/commit", map[string]string{
		"token": token, "requestId": "r1",
	})
	if retry.Code != 200 || decodeBody(t, retry)["effectSeq"] != first["effectSeq"] {
		t.Fatalf("idempotent retry mismatch: %d %s", retry.Code, retry.Body.String())
	}

	snap := doJSON(t, mux, "GET", "/api/admin/snapshot", nil)
	snapBody := decodeBody(t, snap)
	if snapBody["effects"] != float64(1) {
		t.Fatalf("effects = %v, want 1", snapBody["effects"])
	}
	if strings.Contains(snap.Body.String(), token) {
		t.Fatal("raw token must never appear in admin snapshot")
	}
}

func TestHTTPRevokeBeforeCommitHasNoEffect(t *testing.T) {
	s, mux := newTestServer(t)
	iss := decodeBody(t, doJSON(t, mux, "POST", "/api/admin/issue",
		map[string]string{"action": "read", "resource": "doc-42"}))
	token := iss["token"].(string)
	id := iss["id"].(string)

	doJSON(t, mux, "POST", "/api/reserve", map[string]string{
		"token": token, "action": "read", "resource": "doc-42", "requestId": "r1",
	})
	rec := doJSON(t, mux, "POST", "/api/admin/revoke", map[string]string{
		"credentialId": id, "reason": "admin",
	})
	if rec.Code != 200 {
		t.Fatalf("revoke status = %d", rec.Code)
	}
	commit := doJSON(t, mux, "POST", "/api/commit", map[string]string{
		"token": token, "requestId": "r1",
	})
	if commit.Code != 410 {
		t.Fatalf("commit after revoke status = %d, want 410", commit.Code)
	}
	if got := decodeBody(t, commit)["code"]; got != "credential_revoked" {
		t.Fatalf("error code = %v", got)
	}
	if s.store.Snapshot().Effects != 0 {
		t.Fatal("no ledger effect allowed when revoke wins")
	}
}

func TestHTTPAuthorizationAndGenericErrors(t *testing.T) {
	_, mux := newTestServer(t)
	iss := decodeBody(t, doJSON(t, mux, "POST", "/api/admin/issue",
		map[string]string{"action": "read", "resource": "doc-42"}))
	token := iss["token"].(string)

	wrong := doJSON(t, mux, "POST", "/api/reserve", map[string]string{
		"token": token, "action": "delete", "resource": "doc-42", "requestId": "r1",
	})
	if wrong.Code != 403 || decodeBody(t, wrong)["code"] != "not_authorized" {
		t.Fatalf("scope check failed: %d %s", wrong.Code, wrong.Body.String())
	}
	if strings.Contains(wrong.Body.String(), "doc-42") {
		t.Fatal("authorization error must not echo the resource id")
	}

	unknown := doJSON(t, mux, "POST", "/api/reserve", map[string]string{
		"token": "oct1_bogus", "action": "read", "resource": "doc-secret", "requestId": "r2",
	})
	if unknown.Code != 401 || decodeBody(t, unknown)["code"] != "invalid_credential" {
		t.Fatalf("unknown token handling failed: %d %s", unknown.Code, unknown.Body.String())
	}
	if strings.Contains(unknown.Body.String(), "doc-secret") {
		t.Fatal("unknown-token error must not disclose the requested resource")
	}
}

func TestHTTPLostReplyWritesNoBody(t *testing.T) {
	_, mux := newTestServer(t)
	iss := decodeBody(t, doJSON(t, mux, "POST", "/api/admin/issue",
		map[string]string{"action": "read", "resource": "doc-42"}))
	token := iss["token"].(string)
	doJSON(t, mux, "POST", "/api/reserve", map[string]string{
		"token": token, "action": "read", "resource": "doc-42", "requestId": "r1",
	})

	// ResponseRecorder is not an http.Hijacker, so dropResponse writes nothing
	// at all: the test asserts the empty body that a real client would see as
	// a closed connection, while the effect was committed server-side.
	rec := doJSON(t, mux, "POST", "/api/commit", map[string]any{
		"token": token, "requestId": "r1", "simulateLostReply": true,
	})
	if rec.Body.Len() != 0 {
		t.Fatalf("lost-reply response must have an empty body, got %q", rec.Body.String())
	}
	// Retrying the same request replays the stored result and adds no effect.
	retry := doJSON(t, mux, "POST", "/api/commit", map[string]string{
		"token": token, "requestId": "r1",
	})
	if retry.Code != 200 || decodeBody(t, retry)["effectSeq"] != float64(1) {
		t.Fatalf("idempotent retry after lost reply failed: %d %s", retry.Code, retry.Body.String())
	}
	snap := decodeBody(t, doJSON(t, mux, "GET", "/api/admin/snapshot", nil))
	if snap["effects"] != float64(1) {
		t.Fatalf("effects after retry = %v, want 1", snap["effects"])
	}
}

func TestHTTPAdvanceClockAndTTLRelease(t *testing.T) {
	_, mux := newTestServer(t)
	iss := decodeBody(t, doJSON(t, mux, "POST", "/api/admin/issue",
		map[string]string{"action": "read", "resource": "doc-9"}))
	token := iss["token"].(string)

	doJSON(t, mux, "POST", "/api/reserve", map[string]string{
		"token": token, "action": "read", "resource": "doc-9", "requestId": "r-old",
	})
	adv := doJSON(t, mux, "POST", "/api/admin/clock/advance", map[string]int64{"millis": 31000})
	if adv.Code != 200 {
		t.Fatalf("advance status = %d", adv.Code)
	}
	fresh := doJSON(t, mux, "POST", "/api/reserve", map[string]string{
		"token": token, "action": "read", "resource": "doc-9", "requestId": "r-new",
	})
	if fresh.Code != 200 || decodeBody(t, fresh)["requestId"] != "r-new" {
		t.Fatalf("fresh reservation after TTL failed: %d %s", fresh.Code, fresh.Body.String())
	}
	late := doJSON(t, mux, "POST", "/api/commit", map[string]string{
		"token": token, "requestId": "r-old",
	})
	if late.Code != 409 || decodeBody(t, late)["code"] != "reservation_lost" {
		t.Fatalf("late old request must be rejected: %d %s", late.Code, late.Body.String())
	}
}

func TestSafeLoggerRedactsRawTokens(t *testing.T) {
	var buf bytes.Buffer
	lg := newSafeLogger(&buf)
	lg.Log("demo.event", map[string]any{
		"credential_id": "cred_abc",
		"token":         "oct1_" + strings.Repeat("x", 30),
		"note":          "oct1_" + strings.Repeat("y", 25),
	})
	out := buf.String()
	if strings.Count(out, "[redacted]") < 2 {
		t.Fatalf("expected two redactions, got: %s", out)
	}
	if strings.Contains(out, "xxx") || strings.Contains(out, "yyy") {
		t.Fatalf("raw token material leaked into log: %s", out)
	}
}
