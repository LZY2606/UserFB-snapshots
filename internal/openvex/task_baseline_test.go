package openvex

import (
	"bytes"
	"encoding/hex"
	"encoding/json"
	"strings"
	"testing"

	"golang.org/x/vuln/internal/govulncheck"
)

func TestTaskBaselineOpenVEXStream(t *testing.T) {
	const scan = `{"config":{"scan_level":"symbol"}}
{"osv":{"id":"LOCAL-OVX-001","summary":"Local compatibility finding"}}
{"finding":{"osv":"LOCAL-OVX-001","trace":[{"module":"example.invalid/library","version":"v1.2.3","package":"example.invalid/library","function":"Example"}]}}`
	decode := func() Document {
		t.Helper()
		var output bytes.Buffer
		h := NewHandler(&output)
		if err := govulncheck.HandleJSON(strings.NewReader(scan), h); err != nil {
			t.Fatal(err)
		}
		if err := h.Flush(); err != nil {
			t.Fatal(err)
		}
		var doc Document
		if err := json.Unmarshal(output.Bytes(), &doc); err != nil {
			t.Fatal(err)
		}
		return doc
	}

	first, second := decode(), decode()
	const prefix = "govulncheck/vex:"
	hash, ok := strings.CutPrefix(first.ID, prefix)
	digest, err := hex.DecodeString(hash)
	if !ok || err != nil || len(digest) != 32 || first.ID != second.ID {
		t.Fatalf("document IDs not stable content digests: %q; %q", first.ID, second.ID)
	}
	if len(first.Statements) != 1 {
		t.Fatalf("statement count: %d", len(first.Statements))
	}
	statement := first.Statements[0]
	if statement.Vulnerability.Name != "LOCAL-OVX-001" || statement.Status != StatusAffected ||
		len(statement.Products) != 1 || len(statement.Products[0].Subcomponents) != 1 ||
		statement.Products[0].Subcomponents[0].ID != "pkg:golang/example.invalid%2Flibrary@v1.2.3" {
		t.Fatalf("unexpected single-component statement: %+v", statement)
	}
	t.Log("OPENVEX_BASELINE local scan stream, affected PURL, stable SHA-256 ID")
}
