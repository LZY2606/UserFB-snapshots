package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func testMux() *http.ServeMux {
	mux := http.NewServeMux()
	mux.HandleFunc("/api/state", apiState)
	mux.HandleFunc("/api/event", apiEvent)
	return mux
}

func do(t *testing.T, mux *http.ServeMux, path, body string) (int, string) {
	t.Helper()
	req, err := http.NewRequest(http.MethodPost, path, strings.NewReader(body))
	if err != nil {
		t.Fatal(err)
	}
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, req)
	return rec.Code, rec.Body.String()
}

func TestAPIRejectsBadSessionAndEmptyEvent(t *testing.T) {
	mux := testMux()
	if code, _ := do(t, mux, "/api/state", `{}`); code != http.StatusBadRequest {
		t.Fatalf("missing session: code %d, want 400", code)
	}
	if code, _ := do(t, mux, "/api/event", `{"session":"x"}`); code != http.StatusUnprocessableEntity {
		t.Fatalf("missing event: code %d, want 422", code)
	}
}

func TestAPIAdvanceReportsState(t *testing.T) {
	mux := testMux()
	code, body := do(t, mux, "/api/event", `{"session":"api-test","event":{"op":"retry","request":"r1","events":[{"time":3,"kind":"chunk","request":"r1","data":"abc"}]}}`)
	if code != http.StatusOK {
		t.Fatalf("schedule code = %d: %s", code, body)
	}
	code, body = do(t, mux, "/api/event", `{"session":"api-test","event":{"op":"advance","time":3}}`)
	if code != http.StatusOK {
		t.Fatalf("advance code = %d: %s", code, body)
	}
	var resp struct {
		State struct {
			Clock int `json:"clock"`
			Page  struct {
				ReceivedBytes int    `json:"receivedBytes"`
				Status        string `json:"status"`
			} `json:"page"`
		} `json:"state"`
	}
	if err := json.Unmarshal([]byte(body), &resp); err != nil {
		t.Fatal(err)
	}
	if resp.State.Clock != 3 || resp.State.Page.ReceivedBytes != 3 {
		t.Fatalf("unexpected state: %+v", resp.State)
	}
}

func TestAPIStateIsPerSession(t *testing.T) {
	mux := testMux()
	do(t, mux, "/api/event", `{"session":"iso-a","event":{"op":"retry","request":"r","events":[{"time":5,"kind":"chunk","request":"r","data":"a"}]}}`)
	do(t, mux, "/api/event", `{"session":"iso-a","event":{"op":"advance","time":5}}`)
	_, body := do(t, mux, "/api/state", `{"session":"iso-b"}`)
	var resp struct {
		State struct {
			Clock int `json:"clock"`
		} `json:"state"`
	}
	if err := json.Unmarshal([]byte(body), &resp); err != nil {
		t.Fatal(err)
	}
	if resp.State.Clock != 0 {
		t.Fatalf("session b clock = %d, want 0", resp.State.Clock)
	}
}

func TestStaticAssetsServeThePage(t *testing.T) {
	assets, err := staticAssets("")
	if err != nil {
		t.Fatal(err)
	}
	mux := http.NewServeMux()
	mux.Handle("/", http.FileServer(http.FS(assets)))
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("GET / code = %d", rec.Code)
	}
	if !strings.Contains(rec.Body.String(), "应用网络故障演练器") {
		t.Fatalf("index.html does not look like the simulator page")
	}
}
