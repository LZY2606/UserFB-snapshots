package main

import (
	"encoding/json"
	"io"
	"strings"
	"sync"
	"time"
)

// safeLogger writes structured JSON log lines and defensively redacts any
// field whose name or string value could carry a raw credential. The store
// itself never logs tokens; this is the second line of defense.
type safeLogger struct {
	mu sync.Mutex
	w  io.Writer
}

func newSafeLogger(w io.Writer) *safeLogger { return &safeLogger{w: w} }

var sensitiveNameFragments = []string{"token", "credential_raw", "secret", "password"}

func (l *safeLogger) Log(event string, fields map[string]any) {
	redacted := make(map[string]any, len(fields)+2)
	for k, v := range fields {
		redacted[k] = redactField(k, v)
	}
	redacted["event"] = event
	redacted["ts"] = time.Now().UTC().Format(time.RFC3339Nano)

	b, err := json.Marshal(redacted)
	if err != nil {
		return
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	_, _ = l.w.Write(append(b, '\n'))
}

func redactField(name string, v any) any {
	lower := strings.ToLower(name)
	for _, frag := range sensitiveNameFragments {
		if strings.Contains(lower, frag) {
			return "[redacted]"
		}
	}
	if s, ok := v.(string); ok && looksLikeRawToken(s) {
		return "[redacted]"
	}
	return v
}

// looksLikeRawToken matches the oct1_ prefix plus the long random body issued
// by the store, catching accidental token logging regardless of field name.
func looksLikeRawToken(s string) bool {
	return strings.HasPrefix(s, "oct1_") && len(s) >= len("oct1_")+20
}
