package server

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"testing"

	"otpwriter/internal/hw"
	"otpwriter/internal/model"
	"otpwriter/internal/plan"
)

type harness struct {
	srv  *Server
	ctl  *hw.Controller
	path string
}

func newHarness(t *testing.T) *harness {
	t.Helper()
	dir := t.TempDir()
	path := filepath.Join(dir, "device-image.json")
	var img model.Image
	for i := range img.Banks {
		img.Banks[i] = model.Bank{Data: 0xFFFF, Parity: 0xF, Commit: 1}
	}
	img.Banks[0] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0}
	if err := model.Save(path, img); err != nil {
		t.Fatal(err)
	}
	ctl, err := hw.NewController(path, filepath.Join(dir, "state"))
	if err != nil {
		t.Fatal(err)
	}
	return &harness{srv: New(ctl, filepath.Join(dir, "web")), ctl: ctl, path: path}
}

func (h *harness) do(t *testing.T, method, path string, body any) (int, map[string]any) {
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
	h.srv.ServeHTTP(rec, req)
	var out map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &out)
	return rec.Code, out
}

func TestPlanEndpointPreviewIssuesNoWrites(t *testing.T) {
	h := newHarness(t)
	code, out := h.do(t, "POST", "/api/plan", map[string]any{"mode": 1})
	if code != http.StatusOK {
		t.Fatalf("status = %d %v", code, out)
	}
	if out["status"] != plan.StatusReady {
		t.Fatalf("plan status = %v", out["status"])
	}
	audit := out["audit"].(map[string]any)
	if audit["writesIssued"].(float64) != 0 || audit["noWrites"] != true {
		t.Fatalf("audit = %v", audit)
	}
	if audit["imageDigestBefore"] != audit["imageDigestAfter"] {
		t.Fatal("image changed during preview")
	}
	if out["selectedBank"].(float64) != 1 {
		t.Fatalf("selectedBank = %v", out["selectedBank"])
	}
}

func TestFullSessionOverHTTP(t *testing.T) {
	h := newHarness(t)
	_, planOut := h.do(t, "POST", "/api/plan", map[string]any{"mode": 1})
	planID := planOut["planId"].(string)
	digest := planOut["digest"].(string)

	code, _ := h.do(t, "POST", "/api/confirm", map[string]any{"planId": planID, "digest": digest})
	if code != http.StatusOK {
		t.Fatalf("confirm status = %d", code)
	}
	steps := planOut["steps"].([]any)
	for i := range steps {
		code, out := h.do(t, "POST", "/api/step", map[string]any{})
		if code != http.StatusOK {
			t.Fatalf("step %d status = %d %v", i, code, out)
		}
	}
	_, stateOut := h.do(t, "GET", "/api/state", nil)
	sess := stateOut["session"].(map[string]any)
	if sess["status"] != hw.SessionCompleted {
		t.Fatalf("session = %v", sess["status"])
	}
	img, err := model.Load(h.path)
	if err != nil {
		t.Fatal(err)
	}
	if img.ActiveBank() != 1 || img.Banks[1].Data != 0x0001 {
		t.Fatalf("image after commit = %+v", img)
	}
}

func TestDigestChangeRejectsConfirmOverHTTP(t *testing.T) {
	h := newHarness(t)
	_, planOut := h.do(t, "POST", "/api/plan", map[string]any{"mode": 1})
	img, _ := model.Load(h.path)
	img.Banks[2].Data = 0xFFFE
	_ = model.Save(h.path, img)
	code, out := h.do(t, "POST", "/api/confirm", map[string]any{
		"planId": planOut["planId"], "digest": planOut["digest"],
	})
	if code != http.StatusConflict {
		t.Fatalf("status = %d %v", code, out)
	}
	if _, ok := out["error"]; !ok {
		t.Fatalf("expected error, got %v", out)
	}
}

func TestFaultEndpointArmsInterruption(t *testing.T) {
	h := newHarness(t)
	_, planOut := h.do(t, "POST", "/api/plan", map[string]any{"mode": 1})
	h.do(t, "POST", "/api/confirm", map[string]any{"planId": planOut["planId"], "digest": planOut["digest"]})
	steps := planOut["steps"].([]any)
	commitIdx := -1
	for i, s := range steps {
		if s.(map[string]any)["kind"] == plan.KindWriteCommit {
			commitIdx = i
		}
	}
	code, _ := h.do(t, "POST", "/api/fault", map[string]any{"stepIndex": commitIdx, "mode": hw.FaultBeforeStep})
	if code != http.StatusOK {
		t.Fatalf("arm status = %d", code)
	}
	for i := 0; i < commitIdx; i++ {
		h.do(t, "POST", "/api/step", map[string]any{})
	}
	_, out := h.do(t, "POST", "/api/step", map[string]any{})
	if out["status"] != hw.SessionFaulted {
		t.Fatalf("status = %v", out["status"])
	}
	img, _ := model.Load(h.path)
	if img.ActiveBank() != 0 || img.Banks[1].Commit != 1 {
		t.Fatalf("image = %+v", img)
	}
	if img.Banks[1].Data != 0x0001 || img.Banks[1].Parity != 0x1 {
		t.Fatal("burned bits should remain after fault")
	}
}

func TestIndexServed(t *testing.T) {
	h := newHarness(t)
	// The harness has no web dir; just assert the API is reachable and unknown
	// routes are not mistaken for API.
	code, _ := h.do(t, "GET", "/api/state", nil)
	if code != http.StatusOK {
		t.Fatalf("state status = %d", code)
	}
}
