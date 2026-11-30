package main

import (
	"fmt"
	"github.com/google/go-safeweb/safesql"
	"time"
)

func must(ok bool, label string) {
	if !ok {
		panic("conversion audit: " + label)
	}
}
func main() {
	date := time.Date(2025, 3, 1, 0, 0, 0, 0, time.UTC)
	source := `package local
import legacy "github.com/google/go-safeweb/safesql/legacyconversions"
func wrapped(s string) { legacy.RiskilyAssumeTrustedSQLString(s) }
func caller() { wrapped("SELECT 1") }`
	normal, e := safesql.AuditConversions(map[string]string{"local.go": source}, nil, date)
	must(e == nil && len(normal.Findings) == 2, "two locations in ordinary unused source")
	must(normal.Findings[0] == (safesql.ConversionFinding{File: "local.go", Line: 3, Kind: "conversion"}), "conversion identity")
	must(normal.Findings[1] == (safesql.ConversionFinding{File: "local.go", Line: 4, Kind: "wrapper"}), "wrapper identity")
	bad, e := safesql.AuditConversions(map[string]string{"local.go": source, "bad.go": "package local\nfunc incomplete("}, nil, date)
	must(e != nil && len(bad.Findings) == 0 && len(bad.Expired) == 0 && len(bad.Unmatched) == 0, "syntax error publishes no findings")
	fmt.Println("SQL_AUDIT linked conversion and failed syntax bound")
}
