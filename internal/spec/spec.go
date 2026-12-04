// Package spec loads the packaged decision-table JSON and parses
// browser-submitted drafts without touching any online configuration
// service or external solver.
package spec

import (
	"encoding/json"
	"fmt"
	"os"

	"ruleserver/internal/engine"
)

// LoadFile reads and decodes a packaged table file.
func LoadFile(path string) (*engine.RawSpec, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, fmt.Errorf("read table file: %w", err)
	}
	return Parse(data)
}

// Parse decodes and minimally checks raw table JSON. Full semantic
// validation happens in engine.Build so the server can keep serving the
// last published table while a draft is invalid.
func Parse(data []byte) (*engine.RawSpec, error) {
	var raw engine.RawSpec
	if err := json.Unmarshal(data, &raw); err != nil {
		return nil, fmt.Errorf("invalid JSON: %w", err)
	}
	if len(raw.Fields) == 0 {
		return nil, fmt.Errorf("table has no fields")
	}
	return &raw, nil
}

// Validate builds a spec from raw JSON and returns the validation error
// (or nil). Invalid drafts are reported but never overwrite the published
// table.
func Validate(raw *engine.RawSpec) (*engine.Spec, error) {
	return engine.Build(raw)
}
