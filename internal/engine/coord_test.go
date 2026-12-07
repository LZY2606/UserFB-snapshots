package engine

import "testing"

func TestColumnNameAndParse(t *testing.T) {
	cases := map[int]string{1: "A", 26: "Z", 27: "AA", 28: "AB", 32: "AF"}
	for col, want := range cases {
		if got := ColumnName(col); got != want {
			t.Fatalf("ColumnName(%d) = %q, want %q", col, got, want)
		}
	}
	for addr, want := range map[string]Coord{
		"A1": {1, 1}, "af40": {40, 32}, "Ab12": {12, 28},
	} {
		c, err := ParseCoord(addr)
		if err != nil {
			t.Fatalf("ParseCoord(%q): %v", addr, err)
		}
		if c != want {
			t.Fatalf("ParseCoord(%q) = %v, want %v", addr, c, want)
		}
		if got := c.String(); got != map[string]string{
			"A1": "A1", "af40": "AF40", "Ab12": "AB12",
		}[addr] {
			t.Fatalf("String() = %q for %q", got, addr)
		}
	}
	for _, bad := range []string{"", "1", "A", "A0", "A01", "AG1", "A41", "A1B", " A1 B"} {
		if _, err := ParseCoord(bad); err == nil {
			t.Fatalf("ParseCoord(%q) should fail", bad)
		}
	}
}
