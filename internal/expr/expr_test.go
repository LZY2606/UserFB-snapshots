package expr

import (
	"strings"
	"testing"
)

func TestPrecedenceAndIDs(t *testing.T) {
	cases := map[string]int64{
		"1+2*3":       7,
		"(1+2)*3":     9,
		"2*3+4*5":     26,
		"-2*3":        -6,
		"-(1+2)*3":    -9,
		"--3":         3,
		"+4":          4,
		"-2147483648": -2147483648,
	}
	for src, want := range cases {
		p, err := Parse(src)
		if err != nil {
			t.Fatalf("%s: %v", src, err)
		}
		got, err := p.Eval(func(string) (int64, error) { return 0, nil })
		if err != nil || got != want {
			t.Fatalf("%s = %d,%v want %d", src, got, err, want)
		}
	}
	p := MustParse("a1 + b_2 * (cA - 3)")
	if len(p.Refs) != 3 || p.Refs[0] != "a1" || p.Refs[1] != "b_2" || p.Refs[2] != "cA" {
		t.Fatalf("refs %v", p.Refs)
	}
}

func TestGrammarRejects(t *testing.T) {
	for _, src := range []string{"", "1+", "a.b", "1/2", "**3", "(1+2", "f(1)", "1++", "2147483649", "a@1"} {
		if _, err := Parse(src); err == nil {
			t.Fatalf("Parse(%q) should fail", src)
		}
	}
	// 2147483648 alone parses but cannot evaluate (the lexer reserves it for
	// the most-negative literal).
	if _, err := Parse("2147483648"); err != nil {
		t.Fatalf("2147483648 should lex: %v", err)
	}
	// The lexer stops at the first non-digit, so "1 2" reads as two tokens;
	// "1 2" still fails because the parser rejects the trailing 2.
	if _, err := Parse("1 2"); err == nil {
		t.Fatal("two adjacent literals should be rejected as trailing tokens")
	}
}

func TestOverflowAtEveryStep(t *testing.T) {
	for _, src := range []string{"2147483647+1", "-2147483648-1", "65536*65536", "-( -2147483648 )"} {
		p, err := Parse(src)
		if err != nil {
			t.Fatalf("%s: %v", src, err)
		}
		if _, err := p.Eval(func(string) (int64, error) { return 0, nil }); err == nil || !strings.Contains(err.Error(), "overflow") {
			t.Fatalf("%s should overflow, got %v", src, err)
		}
	}
}

func TestNormalize(t *testing.T) {
	for _, src := range []string{"1+2*3", "( 1 + ( 2 * 3 ) )", "1 + 2 * 3"} {
		n, err := Normalize(src)
		if err != nil {
			t.Fatal(err)
		}
		if n != "(1 + (2 * 3))" {
			t.Fatalf("Normalize(%q)=%q", src, n)
		}
	}
}
