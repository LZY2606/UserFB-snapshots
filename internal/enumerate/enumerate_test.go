package enumerate_test

import (
	"sort"
	"testing"

	"ruleserver/internal/engine"
	"ruleserver/internal/enumerate"
)

// TestCrossChecks builds several small tables and asserts the brute-force
// enumeration agrees with the partition engine: every brute-force config
// gets the same row hits through the engine, and every engine witness is
// present with the same classification in brute-force output.
func TestCrossChecks(t *testing.T) {
	cases := []struct {
		name     string
		raw      *engine.RawSpec
		gapRegs  int // engine gap regions
		confRegs int // engine conflict regions
		minGap   any
		minCon   any
	}{
		{
			name: "adjacent",
			raw: &engine.RawSpec{
				Fields: []engine.Field{{ID: "x", Kind: "integer", Min: 0, Max: 9}},
				Rows: []engine.Row{
					{ID: "r1", Action: "LOW", Conditions: engine.Conditions{"x": []any{0, 4}}},
					{ID: "r2", Action: "HIGH", Conditions: engine.Conditions{"x": []any{5, 9}}},
				},
			},
			gapRegs: 0, confRegs: 0,
		},
		{
			name: "overlap",
			raw: &engine.RawSpec{
				Fields: []engine.Field{{ID: "x", Kind: "integer", Min: 0, Max: 9}},
				Rows: []engine.Row{
					{ID: "r1", Action: "LOW", Conditions: engine.Conditions{"x": []any{0, 6}}},
					{ID: "r2", Action: "HIGH", Conditions: engine.Conditions{"x": []any{5, 9}}},
				},
			},
			gapRegs: 0, confRegs: 1, minCon: 5,
		},
		{
			name: "hole",
			raw: &engine.RawSpec{
				Fields: []engine.Field{{ID: "x", Kind: "integer", Min: 0, Max: 9}},
				Rows: []engine.Row{
					{ID: "r1", Action: "LOW", Conditions: engine.Conditions{"x": []any{0, 3}}},
					{ID: "r2", Action: "HIGH", Conditions: engine.Conditions{"x": []any{5, 9}}},
				},
			},
			gapRegs: 1, confRegs: 0, minGap: 4,
		},
		{
			name: "two-field enum",
			raw: &engine.RawSpec{
				Fields: []engine.Field{
					{ID: "m", Kind: "enum", Values: []string{"a", "b"}},
					{ID: "x", Kind: "integer", Min: 0, Max: 2},
				},
				Rows: []engine.Row{
					{ID: "r1", Action: "P", Conditions: engine.Conditions{"m": []any{"a"}, "x": []any{0, 1}}},
					{ID: "r2", Action: "Q", Conditions: engine.Conditions{"m": []any{"a"}, "x": []any{1, 2}}},
				},
			},
			gapRegs: 3, confRegs: 1,
		},
		{
			name: "same-action duplicates",
			raw: &engine.RawSpec{
				Fields: []engine.Field{{ID: "x", Kind: "integer", Min: 0, Max: 4}},
				Rows: []engine.Row{
					{ID: "r1", Action: "A", Conditions: engine.Conditions{"x": []any{0, 4}}},
					{ID: "r2", Action: "A", Conditions: engine.Conditions{"x": []any{0, 4}}},
				},
			},
			gapRegs: 0, confRegs: 0,
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			s, err := engine.Build(tc.raw)
			if err != nil {
				t.Fatal(err)
			}
			eng := s.Analyze()
			bf, err := enumerate.Check(tc.raw)
			if err != nil {
				t.Fatal(err)
			}
			if len(eng.Gaps) != tc.gapRegs || len(eng.Conflicts) != tc.confRegs {
				t.Fatalf("region counts wrong: gaps=%d(want %d) conflicts=%d(want %d)",
					len(eng.Gaps), tc.gapRegs, len(eng.Conflicts), tc.confRegs)
			}
			if tc.minGap != nil && eng.Gaps[0].Witness.Config["x"] != tc.minGap {
				t.Fatalf("min gap witness = %v, want %v", eng.Gaps[0].Witness.Config["x"], tc.minGap)
			}
			if tc.minCon != nil && eng.Conflicts[0].Witness.Config["x"] != tc.minCon {
				t.Fatalf("min conflict witness = %v, want %v", eng.Conflicts[0].Witness.Config["x"], tc.minCon)
			}
			// Strong equivalence: for EVERY brute-force configuration the
			// engine must return the same matching row set.
			for key, wantRows := range bf.ConfigRows {
				cfg := keyToConfig(s, key)
				gotRows, err := s.Matches(cfg)
				if err != nil {
					t.Fatalf("Matches(%v): %v", cfg, err)
				}
				sort.Strings(wantRows)
				sort.Strings(gotRows)
				if !equalStrings(wantRows, gotRows) {
					t.Fatalf("config %v: brute rows %v != engine rows %v", cfg, wantRows, gotRows)
				}
			}
			// Every engine witness must be a brute-force finding of the same kind.
			bfGapKeys := map[string]bool{}
			for _, f := range bf.Gaps {
				bfGapKeys[configKey(f.Witness.Config)] = true
			}
			bfConfKeys := map[string]bool{}
			for _, f := range bf.Conflicts {
				bfConfKeys[configKey(f.Witness.Config)] = true
			}
			for _, f := range eng.Gaps {
				if !bfGapKeys[configKey(f.Witness.Config)] {
					t.Fatalf("engine gap witness %v absent from brute-force gaps", f.Witness.Config)
				}
			}
			for _, f := range eng.Conflicts {
				if !bfConfKeys[configKey(f.Witness.Config)] {
					t.Fatalf("engine conflict witness %v absent from brute-force conflicts", f.Witness.Config)
				}
			}
			// Every brute-force finding must belong to an engine region of
			// the same kind: re-walk via Matches classification.
			for _, f := range bf.Gaps {
				rows, _ := s.Matches(f.Witness.Config)
				if len(rows) != 0 {
					t.Fatalf("brute gap %v matched rows %v in engine", f.Witness.Config, rows)
				}
			}
			for _, f := range bf.Conflicts {
				rows, _ := s.Matches(f.Witness.Config)
				acts := map[string]bool{}
				for _, rid := range rows {
					for _, r := range s.Rows {
						if r.ID == rid {
							acts[r.Action] = true
						}
					}
				}
				if len(acts) < 2 {
					t.Fatalf("brute conflict %v not conflicting in engine", f.Witness.Config)
				}
			}
			if bf.Checked == 0 {
				t.Fatal("brute force checked nothing")
			}
		})
	}
}

// keyToConfig rebuilds a Config from the enumerator's "|" key format.
func keyToConfig(s *engine.Spec, key string) engine.Config {
	parts := split(key, '|')
	cfg := engine.Config{}
	for fi, f := range s.Fields {
		if fi >= len(parts) {
			break
		}
		if f.Kind == "integer" {
			n := 0
			neg := false
			for _, ch := range parts[fi] {
				if ch == '-' {
					neg = true
					continue
				}
				n = n*10 + int(ch-'0')
			}
			if neg {
				n = -n
			}
			cfg[f.ID] = n
		} else {
			cfg[f.ID] = parts[fi]
		}
	}
	return cfg
}

func split(s string, sep byte) []string {
	var out []string
	start := 0
	for i := 0; i < len(s); i++ {
		if s[i] == sep {
			out = append(out, s[start:i])
			start = i + 1
		}
	}
	out = append(out, s[start:])
	return out
}

func equalStrings(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func configKey(c engine.Config) string {
	// Deterministic key independent of map iteration.
	keys := make([]string, 0, len(c))
	for k := range c {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	out := ""
	for i, k := range keys {
		if i > 0 {
			out += "|"
		}
		switch v := c[k].(type) {
		case int:
			out += itoa(v)
		case string:
			out += v
		default:
			out += "?"
		}
	}
	return out
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	neg := n < 0
	if neg {
		n = -n
	}
	var b [20]byte
	i := len(b)
	for n > 0 {
		i--
		b[i] = byte('0' + n%10)
		n /= 10
	}
	if neg {
		i--
		b[i] = '-'
	}
	return string(b[i:])
}

func TestBruteForceRefusesLargeDomain(t *testing.T) {
	raw := &engine.RawSpec{
		Fields: []engine.Field{{ID: "x", Kind: "integer", Min: 0, Max: 1_000_000}},
		Rows:   []engine.Row{{ID: "r1", Action: "A", Conditions: engine.Conditions{}}},
	}
	if _, err := enumerate.Check(raw); err == nil {
		t.Fatal("brute force must refuse million-scale domains")
	}
}
