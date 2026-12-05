// Command checkdriver is a stdin/stdout bridge used by test/checks.mjs. It
// exercises the real HTTP handlers in-process (httptest.ResponseRecorder), so
// checks cover routing, JSON encoding, the controller, and planning without
// requiring a listening socket. This exists because the task environment's
// sandbox blocks local port binding; the browser demo uses the real server.
package main

import (
	"bufio"
	"bytes"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"

	"net/http/httptest"

	"otpwriter/internal/hw"
	"otpwriter/internal/model"
	"otpwriter/internal/server"
)

type request struct {
	Cmd    string         `json:"cmd"`
	Method string         `json:"method"`
	Path   string         `json:"path"`
	Body   map[string]any `json:"body"`
	// Setup describes a fresh temporary device image for each check.
	Setup *setup `json:"setup"`
}

type setup struct {
	Banks []model.Bank `json:"banks"`
}

type response struct {
	OK   bool            `json:"ok"`
	Code int             `json:"code,omitempty"`
	Body json.RawMessage `json:"body,omitempty"`
	Err  string          `json:"error,omitempty"`
	// Digest is the on-disk image digest after the call, observed independently
	// of the HTTP response so checks can prove writes did or did not occur.
	Digest string `json:"digest,omitempty"`
}

type session struct {
	dir  string
	path string
	ctl  *hw.Controller
	srv  *server.Server
}

func newSession(dir string, banks []model.Bank) (*session, error) {
	path := filepath.Join(dir, "device-image.json")
	img := model.Image{Banks: [model.BankCount]model.Bank{}}
	if banks != nil {
		if len(banks) != model.BankCount {
			return nil, fmt.Errorf("setup needs 8 banks")
		}
		copy(img.Banks[:], banks)
	} else {
		for i := range img.Banks {
			img.Banks[i] = model.Bank{Data: 0xFFFF, Parity: 0xF, Commit: 1}
		}
	}
	if err := model.Save(path, img); err != nil {
		return nil, err
	}
	ctl, err := hw.NewController(path, filepath.Join(dir, "state"))
	if err != nil {
		return nil, err
	}
	return &session{dir: dir, path: path, ctl: ctl, srv: server.New(ctl, filepath.Join(dir, "web"))}, nil
}

func (s *session) do(req request) response {
	var buf bytes.Buffer
	if req.Body != nil {
		_ = json.NewEncoder(&buf).Encode(req.Body)
	}
	hr := httptest.NewRequest(req.Method, req.Path, &buf)
	hr.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	s.srv.ServeHTTP(rec, hr)

	resp := response{OK: rec.Code >= 200 && rec.Code < 300, Code: rec.Code}
	resp.Body = json.RawMessage(rec.Body.Bytes())
	if !resp.OK {
		var e struct {
			Error string `json:"error"`
		}
		if json.Unmarshal(rec.Body.Bytes(), &e) == nil {
			resp.Err = e.Error
		} else {
			resp.Err = rec.Body.String()
		}
	}
	if img, err := model.Load(s.path); err == nil {
		resp.Digest = img.Digest()
	}
	return resp
}

func main() {
	// One session per check group; the JS side sends a reset when needed.
	var cur *session
	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 1024*1024), 8*1024*1024)
	enc := json.NewEncoder(os.Stdout)
	for scanner.Scan() {
		line := bytes.TrimSpace(scanner.Bytes())
		if len(line) == 0 {
			continue
		}
		var req request
		if err := json.Unmarshal(line, &req); err != nil {
			_ = enc.Encode(response{OK: false, Err: "bad request: " + err.Error()})
			continue
		}
		switch req.Cmd {
		case "reset":
			if cur != nil {
				_ = os.RemoveAll(cur.dir)
			}
			dir, err := os.MkdirTemp("", "otpcheck-*")
			if err != nil {
				_ = enc.Encode(response{OK: false, Err: err.Error()})
				continue
			}
			s, err := newSession(dir, req.Setup.banks())
			if err != nil {
				_ = enc.Encode(response{OK: false, Err: err.Error()})
				continue
			}
			cur = s
			_ = enc.Encode(response{OK: true})
		case "call":
			if cur == nil {
				_ = enc.Encode(response{OK: false, Err: "no session; send reset first"})
				continue
			}
			_ = enc.Encode(cur.do(req))
		case "quit":
			if cur != nil {
				_ = os.RemoveAll(cur.dir)
			}
			return
		default:
			_ = enc.Encode(response{OK: false, Err: "unknown cmd " + req.Cmd})
		}
	}
}

func (s *setup) banks() []model.Bank {
	if s == nil {
		return nil
	}
	return s.Banks
}
