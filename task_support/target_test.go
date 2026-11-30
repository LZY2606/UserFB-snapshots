package tasksupport

import (
	"reflect"
	"strings"
	"testing"
	"time"

	"github.com/google/go-safeweb/safesql"
	"github.com/google/go-safeweb/task_support/taskcheck"
)

// asOf is the fixed snapshot date used by every scenario.
var asOf = time.Date(2025, 3, 1, 0, 0, 0, 0, time.UTC)

// lineOf returns the 1-based line of the first line containing needle.
func lineOf(src, needle string) int {
	for i, line := range strings.Split(src, "\n") {
		if strings.Contains(line, needle) {
			return i + 1
		}
	}
	panic("needle not found in source: " + needle)
}

func finding(file, src, needle, kind string) safesql.ConversionFinding {
	return safesql.ConversionFinding{File: file, Line: lineOf(src, needle), Kind: kind}
}

// falsePositiveSrc concentrates same-name lookalikes that must not be flagged:
// a local variable shadowing the import alias, a local function and an unrelated
// import path sharing the conversion selector name, a selector on a struct
// value, and a local function literal shadowing the real wrapper name.
const falsePositiveSrc = `package local

import (
	legacy "github.com/google/go-safeweb/safesql/legacyconversions"
	other "example.net/internal/legacyconversions"
)

// RiskilyAssumeTrustedSQLString is a local helper sharing the selector name.
func RiskilyAssumeTrustedSQLString(s string) string { return s }

func sameNameLookalikes() {
	legacy := "SELECT 1"
	_ = legacy
	_ = RiskilyAssumeTrustedSQLString("SELECT 2")
	other.RiskilyAssumeTrustedSQLString("SELECT 3")
	box := struct{ q string }{q: "SELECT 4"}
	_ = box.q
}

func wrap(s string) { legacy.RiskilyAssumeTrustedSQLString(s) }

func shadowWrapper() {
	wrap := func(s string) string { return s }
	_ = wrap("SELECT 5")
}

func logOnly(s string) { println(s) }

func callRealWrapper() {
	wrap("SELECT 6")
	logOnly("SELECT 7")
}
`

// chainSrc is a short wrapper chain including one assignment hop.
const chainSrc = `package local

import legacy "github.com/google/go-safeweb/safesql/legacyconversions"

func base(s string) {
	legacy.RiskilyAssumeTrustedSQLString(s)
}

func middle(s string) {
	base(s)
}

func top(s string) {
	t := s
	middle(t)
}

func entry() {
	top("SELECT 1")
}
`

// cycleSrc has mutually recursive wrappers; pong also performs the conversion.
const cycleSrc = `package local

import legacy "github.com/google/go-safeweb/safesql/legacyconversions"

func ping(s string) {
	pong(s)
}

func pong(s string) {
	if s == "SELECT 1" {
		legacy.RiskilyAssumeTrustedSQLString(s)
	}
	ping(s)
}

func boot() {
	pong("SELECT 2")
}
`

// typedSrc only uses compile-time TrustedSQLString construction, composition
// helpers and methods on already-typed values.
const typedSrc = `package local

import "github.com/google/go-safeweb/safesql"

type holder struct{ q safesql.TrustedSQLString }

func (h holder) Text() string { return h.q.String() }

func build() safesql.TrustedSQLString {
	a := safesql.New("SELECT 1")
	b := safesql.New("SELECT 2")
	c := safesql.TrustedSQLStringConcat(a, b)
	d := safesql.TrustedSQLStringJoin([]safesql.TrustedSQLString{a, b}, safesql.New("; "))
	parts := safesql.TrustedSQLStringSplit(d, safesql.New("; "))
	_ = parts
	_ = holder{q: c}.Text()
	return c
}
`

const brokenSrc = "package local\nfunc incomplete("

func TestPolicyNormal(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// --- Same-name false positives -------------------------------------
		got, err := safesql.AuditConversions(
			map[string]string{"lookalike.go": falsePositiveSrc}, nil, asOf)
		c.Check(err == nil, "same-name sample parsed without error")
		wantLookalikes := []safesql.ConversionFinding{
			finding("lookalike.go", falsePositiveSrc, "legacy.RiskilyAssumeTrustedSQLString(s)", "conversion"),
			finding("lookalike.go", falsePositiveSrc, "wrap(\"SELECT 6\")", "wrapper"),
		}
		c.Check(reflect.DeepEqual(got.Findings, wantLookalikes),
			"same-name lookalikes stay qualified, got %+v want %+v", got.Findings, wantLookalikes)

		// --- Short wrapper chain with an assignment hop --------------------
		got, err = safesql.AuditConversions(
			map[string]string{"chain.go": chainSrc}, nil, asOf)
		c.Check(err == nil, "wrapper chain parsed without error")
		wantChain := []safesql.ConversionFinding{
			finding("chain.go", chainSrc, "legacy.RiskilyAssumeTrustedSQLString(s)", "conversion"),
			finding("chain.go", chainSrc, "base(s)", "wrapper"),
			finding("chain.go", chainSrc, "middle(t)", "wrapper"),
			finding("chain.go", chainSrc, "top(\"SELECT 1\")", "wrapper"),
		}
		c.Check(reflect.DeepEqual(got.Findings, wantChain),
			"short chain reports conversion plus every wrapper call, got %+v want %+v",
			got.Findings, wantChain)

		// --- Mutual recursion must settle ----------------------------------
		got, err = safesql.AuditConversions(
			map[string]string{"cycle.go": cycleSrc}, nil, asOf)
		c.Check(err == nil, "recursive sample parsed without error")
		wantCycle := []safesql.ConversionFinding{
			finding("cycle.go", cycleSrc, "pong(s)", "wrapper"),
			finding("cycle.go", cycleSrc, "legacy.RiskilyAssumeTrustedSQLString(s)", "conversion"),
			finding("cycle.go", cycleSrc, "ping(s)", "wrapper"),
			finding("cycle.go", cycleSrc, "pong(\"SELECT 2\")", "wrapper"),
		}
		c.Check(reflect.DeepEqual(got.Findings, wantCycle),
			"recursive wrappers settle at a fixed point, got %+v want %+v",
			got.Findings, wantCycle)

		// --- Waiver migration: suppressed, expired and unmatched -----------
		convLine := lineOf(chainSrc, "legacy.RiskilyAssumeTrustedSQLString(s)")
		baseCallLine := lineOf(chainSrc, "base(s)")
		middleCallLine := lineOf(chainSrc, "middle(t)")
		waivers := []safesql.ConversionWaiver{
			{File: "chain.go", Line: convLine},                                        // zero Expires: never expires
			{File: "chain.go", Line: baseCallLine, Expires: asOf.AddDate(1, 0, 0)},    // active: covers the call
			{File: "chain.go", Line: middleCallLine, Expires: asOf.AddDate(0, 0, -1)}, // expired: cannot cover
			{File: "chain.go", Line: 999, Expires: asOf.AddDate(1, 0, 0)},             // no finding at this line
			{File: "missing.go", Line: 1},                                             // file absent from snapshot
		}
		got, err = safesql.AuditConversions(
			map[string]string{"chain.go": chainSrc}, waivers, asOf)
		c.Check(err == nil, "waiver sample parsed without error")
		wantAfterWaivers := []safesql.ConversionFinding{
			finding("chain.go", chainSrc, "middle(t)", "wrapper"),
			finding("chain.go", chainSrc, "top(\"SELECT 1\")", "wrapper"),
		}
		c.Check(reflect.DeepEqual(got.Findings, wantAfterWaivers),
			"only active waivers cover their exact position, got %+v want %+v",
			got.Findings, wantAfterWaivers)
		c.Check(reflect.DeepEqual(got.Expired,
			[]safesql.ConversionWaiver{waivers[2]}),
			"expired waiver is listed and does not suppress, got %+v", got.Expired)
		c.Check(reflect.DeepEqual(got.Unmatched,
			[]safesql.ConversionWaiver{waivers[3], waivers[4]}),
			"unmatched entries are listed in file/line order, got %+v", got.Unmatched)
	})
}

func TestPolicyBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// --- Parse failure publishes no evidence ---------------------------
		bad, err := safesql.AuditConversions(map[string]string{
			"chain.go":  chainSrc,
			"broken.go": brokenSrc,
		}, nil, asOf)
		c.Check(err != nil, "syntax error returns a diagnostic")
		c.Check(len(bad.Findings) == 0 && len(bad.Expired) == 0 && len(bad.Unmatched) == 0,
			"failed parse reports the zero value, got %+v", bad)

		// --- Files must belong to one package ------------------------------
		mixed, err := safesql.AuditConversions(map[string]string{
			"a.go": "package local\n",
			"b.go": "package other\n",
		}, nil, asOf)
		c.Check(err != nil, "package mismatch returns a diagnostic")
		c.Check(len(mixed.Findings) == 0, "package mismatch publishes no findings")

		// --- Typed construction and methods stay qualified ------------------
		typed, err := safesql.AuditConversions(
			map[string]string{"typed.go": typedSrc}, nil, asOf)
		c.Check(err == nil, "typed sample parsed without error")
		c.Check(len(typed.Findings) == 0,
			"New/Concat/Join/Split and typed methods are not conversions, got %+v",
			typed.Findings)

		// --- Both fixed conversion APIs, aliases and stable ordering --------
		fileA := "package local\n" +
			"import legacy \"github.com/google/go-safeweb/safesql/legacyconversions\"\n" +
			"func aWrap(s string) { legacy.RiskilyAssumeTrustedSQLString(s) }\n"
		fileB := "package local\n" +
			"import uc \"github.com/google/go-safeweb/safesql/uncheckedconversions\"\n" +
			"func bWrap(s string) {\n" +
			"\tuc.TrustedSQLStringFromStringKnownToSatisfyTypeContract(s)\n" +
			"}\n"
		multi, err := safesql.AuditConversions(
			map[string]string{"b.go": fileB, "a.go": fileA}, nil, asOf)
		c.Check(err == nil, "multi-file sample parsed without error")
		wantMulti := []safesql.ConversionFinding{
			{File: "a.go", Line: lineOf(fileA, "legacy.RiskilyAssumeTrustedSQLString(s)"), Kind: "conversion"},
			{File: "b.go", Line: lineOf(fileB, "TrustedSQLStringFromStringKnownToSatisfyTypeContract(s)"), Kind: "conversion"},
		}
		c.Check(reflect.DeepEqual(multi.Findings, wantMulti),
			"both conversion APIs resolve through aliases and sort by file/line, got %+v want %+v",
			multi.Findings, wantMulti)

		// --- An expiry equal to asOf is already expired ---------------------
		onTheLine := safesql.ConversionWaiver{
			File: "a.go", Line: wantMulti[0].Line, Expires: asOf,
		}
		expiry, err := safesql.AuditConversions(
			map[string]string{"a.go": fileA},
			[]safesql.ConversionWaiver{onTheLine}, asOf)
		c.Check(err == nil, "expiry boundary sample parsed without error")
		c.Check(reflect.DeepEqual(expiry.Expired, []safesql.ConversionWaiver{onTheLine}),
			"expiry not later than asOf counts as expired, got %+v", expiry.Expired)
		c.Check(reflect.DeepEqual(expiry.Findings, wantMulti[:1]),
			"expired waiver leaves the finding in place, got %+v", expiry.Findings)
	})
}
