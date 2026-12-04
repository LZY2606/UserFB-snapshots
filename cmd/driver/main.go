// Command driver exposes the credstore over line-delimited JSON on stdio, so
// automated checks can exercise the real Go implementation without binding a
// network port. Each request is handled in its own goroutine and matched by
// id, which allows concurrent in-flight requests and pause-point interleaving.
//
// Request:  {"id":"1","op":"reserve","token":"...","requestId":"r1", ...}
// Success:  {"id":"1","ok":true,"data":{...}}
// Failure:  {"id":"1","ok":false,"error":{"code":"...","message":"..."}}
package main

import (
	"bufio"
	"encoding/json"
	"os"
	"sync"
	"time"

	"onetimecred/internal/credstore"
)

type request struct {
	ID                string `json:"id"`
	Op                string `json:"op"`
	Action            string `json:"action"`
	Resource          string `json:"resource"`
	Token             string `json:"token"`
	RequestID         string `json:"requestId"`
	CredentialID      string `json:"credentialId"`
	Reason            string `json:"reason"`
	Gate              string `json:"gate"`
	Millis            int64  `json:"millis"`
	TTLMillis         int64  `json:"ttlMillis"`
	GateTimeoutMillis int64  `json:"gateTimeoutMillis"`
	// DropReply executes the operation but sends no response line, mirroring
	// the HTTP service's lost-reply simulation. The client must retry with the
	// same request id and observe the stored result.
	DropReply bool `json:"dropReply"`
}

type response struct {
	ID    string              `json:"id"`
	OK    bool                `json:"ok"`
	Data  any                 `json:"data,omitempty"`
	Error *credstore.APIError `json:"error,omitempty"`
}

type driverState struct {
	mu    sync.Mutex
	store *credstore.Store
}

func epoch() time.Time { return time.Date(2026, 12, 5, 9, 0, 0, 0, time.UTC) }

func newState(ttl, gateTimeout time.Duration) *driverState {
	s, _ := credstore.NewControlled(ttl, gateTimeout, epoch())
	return &driverState{store: s}
}

func main() {
	state := newState(30*time.Second, 45*time.Second)
	out := bufio.NewWriter(os.Stdout)
	var outMu sync.Mutex
	var inFlight sync.WaitGroup
	writeResp := func(r response) {
		outMu.Lock()
		defer outMu.Unlock()
		b, _ := json.Marshal(r)
		out.Write(b)
		out.WriteByte('\n')
		out.Flush()
	}

	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 1024*1024), 8*1024*1024)
	for scanner.Scan() {
		line := scanner.Bytes()
		if len(line) == 0 {
			continue
		}
		var req request
		if err := json.Unmarshal(line, &req); err != nil {
			writeResp(response{ID: "", OK: false, Error: &credstore.APIError{
				Code: credstore.CodeBadRequest, Message: "malformed json request",
			}})
			continue
		}
		inFlight.Add(1)
		go func(req request) {
			defer inFlight.Done()
			data, apierr := state.dispatch(&req)
			if req.DropReply && (req.Op == "reserve" || req.Op == "commit") {
				// Simulated lost reply: the state transition already happened,
				// but no response line is ever written for this request id.
				return
			}
			if apierr != nil {
				writeResp(response{ID: req.ID, OK: false, Error: apierr})
				return
			}
			writeResp(response{ID: req.ID, OK: true, Data: data})
		}(req)
	}
	if err := scanner.Err(); err != nil {
		os.Stderr.WriteString("driver: stdin scan error: " + err.Error() + "\n")
	}
	// Let in-flight requests finish and flush before the process exits; this
	// also makes piped (EOF-driven) input work, not just long-lived sessions.
	inFlight.Wait()
}

func (d *driverState) dispatch(req *request) (any, *credstore.APIError) {
	switch req.Op {
	case "reset":
		ttl := time.Duration(req.TTLMillis) * time.Millisecond
		if ttl <= 0 {
			ttl = 30 * time.Second
		}
		gateTimeout := time.Duration(req.GateTimeoutMillis) * time.Millisecond
		if gateTimeout <= 0 {
			gateTimeout = 45 * time.Second
		}
		d.mu.Lock()
		store, _ := credstore.NewControlled(ttl, gateTimeout, epoch())
		d.store = store
		snap := d.store.Snapshot()
		d.mu.Unlock()
		return map[string]any{"reset": true, "now": snap.Now}, nil
	case "issue":
		d.mu.Lock()
		s := d.store
		d.mu.Unlock()
		res, err := s.Issue(req.Action, req.Resource)
		if err != nil {
			return nil, &credstore.APIError{Code: credstore.CodeBadRequest, Message: err.Error()}
		}
		return res, nil
	case "reserve":
		d.mu.Lock()
		s := d.store
		d.mu.Unlock()
		return s.Reserve(req.Token, req.Action, req.Resource, req.RequestID)
	case "commit":
		d.mu.Lock()
		s := d.store
		d.mu.Unlock()
		return s.Commit(req.Token, req.RequestID)
	case "revoke":
		d.mu.Lock()
		s := d.store
		d.mu.Unlock()
		return s.Revoke(req.CredentialID, req.Reason)
	case "lookup":
		d.mu.Lock()
		s := d.store
		d.mu.Unlock()
		return s.Lookup(req.CredentialID)
	case "snapshot":
		d.mu.Lock()
		s := d.store
		d.mu.Unlock()
		return s.Snapshot(), nil
	case "advance":
		d.mu.Lock()
		s := d.store
		d.mu.Unlock()
		return s.Advance(time.Duration(req.Millis) * time.Millisecond)
	case "hold":
		d.mu.Lock()
		s := d.store
		d.mu.Unlock()
		s.HoldGate(req.Gate)
		return map[string]any{"gate": req.Gate, "held": true}, nil
	case "release":
		d.mu.Lock()
		s := d.store
		d.mu.Unlock()
		s.ReleaseGate(req.Gate)
		return map[string]any{"gate": req.Gate, "released": true}, nil
	default:
		return nil, &credstore.APIError{Code: credstore.CodeBadRequest, Message: "unknown op: " + req.Op}
	}
}
