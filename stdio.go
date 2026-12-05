package main

import (
	"bufio"
	"encoding/json"
	"fmt"
	"os"
)

// stdioRequest / stdioResponse are line-delimited JSON-RPC over stdin/stdout.
// It exposes the exact same Service methods as the HTTP API, so the check
// suite can drive the real Go implementation even where loopback binding is
// disabled by the sandbox. All diagnostics go to stderr.
type stdioRequest struct {
	ID      string          `json:"id"`
	Method  string          `json:"method"`
	Payload json.RawMessage `json:"payload"`
}

type stdioResponse struct {
	ID    string `json:"id"`
	OK    bool   `json:"ok"`
	Data  any    `json:"data,omitempty"`
	Error string `json:"error,omitempty"`
}

func runStdio(svc *Service) {
	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 1<<20), 16<<20)
	enc := json.NewEncoder(os.Stdout)

	reply := func(id string, data any, err error) {
		resp := stdioResponse{ID: id}
		if err != nil {
			resp.OK = false
			resp.Error = err.Error()
		} else {
			resp.OK = true
			resp.Data = data
		}
		_ = enc.Encode(resp)
	}

	for scanner.Scan() {
		line := scanner.Bytes()
		if len(line) == 0 {
			continue
		}
		var req stdioRequest
		if err := json.Unmarshal(line, &req); err != nil {
			reply("", nil, fmt.Errorf("invalid stdio request: %w", err))
			continue
		}
		switch req.Method {
		case "ping":
			reply(req.ID, map[string]any{"ok": true, "service": "lrlab"}, nil)
		case "examples":
			reply(req.ID, map[string]any{"ok": true, "examples": Examples()}, nil)
		case "analyze":
			var gr grammarRequest
			if err := json.Unmarshal(req.Payload, &gr); err != nil {
				reply(req.ID, nil, err)
				continue
			}
			out, err := svc.analyze(&gr)
			reply(req.ID, out, err)
		case "parseStart":
			var gr grammarRequest
			if err := json.Unmarshal(req.Payload, &gr); err != nil {
				reply(req.ID, nil, err)
				continue
			}
			out, err := svc.parseStart(&gr)
			reply(req.ID, out, err)
		case "parseStep":
			var gr grammarRequest
			if err := json.Unmarshal(req.Payload, &gr); err != nil {
				reply(req.ID, nil, err)
				continue
			}
			out, err := svc.parseStep(&gr)
			reply(req.ID, out, err)
		default:
			reply(req.ID, nil, fmt.Errorf("unknown method %q", req.Method))
		}
	}
	if err := scanner.Err(); err != nil {
		fmt.Fprintln(os.Stderr, "stdio scanner error:", err)
	}
}
