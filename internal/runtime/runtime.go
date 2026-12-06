// Package runtime exposes engine sessions through a tiny JSON surface. It is
// deliberately in-process: every session is a virtual network, never a proxy
// for a real site.
package runtime

import (
	"context"
	"encoding/json"
	"fmt"

	"netsim/internal/engine"
)

var registry = engine.NewRegistry()

// Export returns the full public state for a session, creating it if needed.
func Export(_ context.Context, session string) (json.RawMessage, error) {
	s, err := registry.Get(session)
	if err != nil {
		return nil, err
	}
	return s.Marshal(), nil
}

// Apply decodes one action, applies it and returns the updated state.
func Apply(_ context.Context, session string, raw json.RawMessage) (json.RawMessage, error) {
	if len(raw) == 0 || string(raw) == "null" {
		return nil, fmt.Errorf("event body is required")
	}
	var action engine.Action
	if err := json.Unmarshal(raw, &action); err != nil {
		return nil, fmt.Errorf("invalid action json: %w", err)
	}
	s, err := registry.Get(session)
	if err != nil {
		return nil, err
	}
	if _, err := s.Apply(action); err != nil {
		return nil, err
	}
	return s.Marshal(), nil
}
