package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strings"
	"testing"
)

func newTestServer(t *testing.T) (http.Handler, *session) {
	t.Helper()
	sess, err := newSession(
		filepath.Join("..", "..", "materials", "channel.json"),
		filepath.Join(t.TempDir(), "state.json"),
	)
	if err != nil {
		t.Fatal(err)
	}
	return buildHandler(sess), sess
}

func doJSON(t *testing.T, h http.Handler, method, path string, body any) map[string]any {
	t.Helper()
	var buf bytes.Buffer
	if body != nil {
		if err := json.NewEncoder(&buf).Encode(body); err != nil {
			t.Fatal(err)
		}
	}
	req := httptest.NewRequest(method, path, &buf)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("%s %s: status %d body %s", method, path, rec.Code, rec.Body.String())
	}
	var out map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &out); err != nil {
		t.Fatalf("decode %s: %v\n%s", path, err, rec.Body.String())
	}
	return out
}

func asMap(t *testing.T, v any) map[string]any {
	t.Helper()
	m, ok := v.(map[string]any)
	if !ok {
		t.Fatalf("not an object: %v", v)
	}
	return m
}

// strOr treats a missing/omitted JSON string as the empty string, which is
// exactly how the UI must read plaintext fields of rejected frames.
func strOr(v any) string {
	if s, ok := v.(string); ok {
		return s
	}
	return ""
}

func TestStaticIndexAndMaterial(t *testing.T) {
	h, _ := newTestServer(t)

	req := httptest.NewRequest("GET", "/", nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), "单向密钥链") {
		t.Fatalf("index page not served: code=%d", rec.Code)
	}
	if !strings.Contains(rec.Body.String(), "不宣称实现 Signal") {
		t.Fatal("page must carry the not-Signal teaching disclaimer")
	}

	material := doJSON(t, h, "GET", "/api/material", nil)
	if material["channel_id_hex"] != "0102030405060708" {
		t.Fatalf("material = %v", material)
	}
}

// TestFullBrowserFlow drives the same endpoints the browser buttons call:
// seal out-of-order frames, tamper, forge a huge index, inject a persistence
// failure, retry, and confirm counts/digests instead of leaked plaintext.
func TestFullBrowserFlow(t *testing.T) {
	h, _ := newTestServer(t)

	// Seal four logical messages; indices 0..3.
	var frame3, frame0 map[string]any
	for i := 0; i < 4; i++ {
		r := doJSON(t, h, "POST", "/api/send", map[string]any{
			"id":             "L" + string(rune('0'+i)),
			"plaintext_utf8": "payload-" + string(rune('0'+i)),
		})
		if r["ok"] != true {
			t.Fatalf("send %d failed: %v", i, r)
		}
		if i == 3 {
			frame3 = r
		}
		if i == 0 {
			frame0 = r
		}
	}

	// Reusing a logical id with a new payload is refused (no index reuse).
	reuse := doJSON(t, h, "POST", "/api/send", map[string]any{"id": "L0", "plaintext_utf8": "changed"})
	if reuse["ok"] != false || reuse["code"] != "index_reuse_forbidden" {
		t.Fatalf("index reuse not blocked: %v", reuse)
	}

	// Tamper index 3 and deliver: rejected, nothing published, nothing moved.
	tampered := doJSON(t, h, "POST", "/api/tamper", map[string]any{"frame_hex": frame3["frame_hex"]})
	bad := doJSON(t, h, "POST", "/api/receive", map[string]any{"frame_hex": tampered["frame_hex"]})
	if bad["ok"] != false || bad["code"] != "authentication_failed" {
		t.Fatalf("tampered accept = %v", bad)
	}
	if strOr(bad["plaintext_utf8"]) != "" || bad["persisted"] != false {
		t.Fatal("unauthenticated frame leaked plaintext or persisted")
	}

	// Forged huge index: bounded gap rejection without cycling the chain.
	forged := doJSON(t, h, "POST", "/api/forge", map[string]any{"index": 5000})
	far := doJSON(t, h, "POST", "/api/receive", map[string]any{"frame_hex": forged["frame_hex"]})
	if far["code"] != "gap_too_large" || far["next_index"].(float64) != 0 {
		t.Fatalf("forged huge index outcome = %v", far)
	}

	// Arm one persistence failure, then deliver the authentic index-3 frame.
	doJSON(t, h, "POST", "/api/arm-fail", map[string]any{"n": 1})
	failed := doJSON(t, h, "POST", "/api/receive", map[string]any{"frame_hex": frame3["frame_hex"]})
	if failed["code"] != "persistence_failed" || strOr(failed["plaintext_utf8"]) != "" {
		t.Fatalf("persistence failure outcome = %v", failed)
	}

	// Same ciphertext retried now commits and publishes the plaintext.
	ok3 := doJSON(t, h, "POST", "/api/receive", map[string]any{"frame_hex": frame3["frame_hex"]})
	if ok3["ok"] != true || ok3["plaintext_utf8"] != "payload-3" {
		t.Fatalf("retry outcome = %v", ok3)
	}
	if ok3["next_index"].(float64) != 4 || ok3["skipped_count"].(float64) != 3 {
		t.Fatalf("post-retry state = %v", ok3)
	}

	// Late index 0 consumes a skipped key; a replay is then a duplicate.
	late := doJSON(t, h, "POST", "/api/receive", map[string]any{"frame_hex": frame0["frame_hex"]})
	if late["ok"] != true || late["consumed_skipped"] != true {
		t.Fatalf("late outcome = %v", late)
	}
	dup := doJSON(t, h, "POST", "/api/receive", map[string]any{"frame_hex": frame0["frame_hex"]})
	if dup["code"] != "duplicate" || strOr(dup["plaintext_utf8"]) != "" {
		t.Fatalf("duplicate outcome = %v", dup)
	}

	// Retry returns byte-identical ciphertext to the original.
	retried := doJSON(t, h, "POST", "/api/retry", map[string]any{"id": "L0"})
	if retried["frame_hex"] != frame0["frame_hex"] {
		t.Fatal("retry must return the exact saved ciphertext")
	}

	status := doJSON(t, h, "GET", "/api/status", nil)
	recv := asMap(t, status["receiver"])
	if recv["next_index"].(float64) != 4 || recv["skipped_count"].(float64) != 2 {
		t.Fatalf("final status = %v", recv)
	}
}
