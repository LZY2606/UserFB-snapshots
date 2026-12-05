package state

import (
	"strings"
	"testing"
)

func TestValidateRejectsBadRules(t *testing.T) {
	cases := map[string]string{
		"empty source":  `{"schema":1,"id":"d","rules":[{"id":"r","source":"","cells":"⠁"}],"text":"x","choices":[]}`,
		"four cells":    `{"schema":1,"id":"d","rules":[{"id":"r","source":"x","cells":"⠁⠂⠄⡀"}],"text":"x","choices":[]}`,
		"latin cells":   `{"schema":1,"id":"d","rules":[{"id":"r","source":"x","cells":"a"}],"text":"x","choices":[]}`,
		"duplicate id":  `{"schema":1,"id":"d","rules":[{"id":"r","source":"x","cells":"⠁"},{"id":"r","source":"y","cells":"⠂"}],"text":"x","choices":[]}`,
		"unknown field": `{"schema":1,"id":"d","rules":[{"id":"r","source":"x","cells":"⠁","extra":1}],"text":"x","choices":[]}`,
	}
	for name, raw := range cases {
		if _, err := Validate([]byte(raw)); err == nil {
			t.Errorf("%s: expected validation error", name)
		}
	}
}

func TestRulesVersionIsStableAndOrderIndependent(t *testing.T) {
	a := []Rule{{ID: "a", Source: "ab", Cells: "⠁"}, {ID: "b", Source: "x", Cells: "⠂", Priority: 2}}
	b := []Rule{{ID: "b", Source: "x", Cells: "⠂", Priority: 2}, {ID: "a", Source: "ab", Cells: "⠁"}}
	va, vb := RulesVersion(a), RulesVersion(b)
	if va != vb {
		t.Fatalf("version depends on input order: %s vs %s", va, vb)
	}
	if !strings.HasPrefix(va, "sha256:") {
		t.Fatalf("unexpected version format: %s", va)
	}
	c := []Rule{{ID: "a", Source: "ab", Cells: "⠁"}, {ID: "b", Source: "x", Cells: "⠂", Priority: 3}}
	if RulesVersion(c) == va {
		t.Fatalf("priority change must change the version")
	}
}

func TestValidateNormalizesChoices(t *testing.T) {
	raw := `{"schema":1,"id":"d","rules":[],"text":"ab","choices":[{"cells":"⠁","source":"x","candidates":["ab","x"]}]}`
	doc, err := Validate([]byte(raw))
	if err != nil {
		t.Fatal(err)
	}
	if len(doc.Choices) != 1 || doc.Choices[0].Source != "x" {
		t.Fatalf("choice not preserved: %+v", doc.Choices)
	}
	if _, ok := ChoicesByCells(doc, "⠁"); !ok {
		t.Fatal("expected choice lookup by cells")
	}
}
