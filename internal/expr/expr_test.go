package expr

import "testing"

func TestEvalBool(t *testing.T) {
	env := Env{"x": int64(0), "rssi": int64(-54), "ok": true}
	cases := []struct {
		expr string
		want bool
	}{
		{"", true},
		{"x==0", true},
		{"x != 0", false},
		{"rssi >= -60", true},
		{"rssi < -60", false},
		{"rssi >= -60 && x == 0", true},
		{"rssi < -60 || x == 0", true},
		{"!(x == 1)", true},
		{"ok == true", true},
		{"(rssi + 6) >= -60", true}, // -48 >= -60
	}
	for _, tc := range cases {
		got, err := EvalBool(tc.expr, env)
		if err != nil {
			t.Fatalf("EvalBool(%q) unexpected error: %v", tc.expr, err)
		}
		if got != tc.want {
			t.Errorf("EvalBool(%q) = %v, want %v", tc.expr, got, tc.want)
		}
	}
}

func TestEvalIntOrderedIncrements(t *testing.T) {
	// Mirrors materials/cases.json normal: x=x+1 twice, executed in order.
	env := Env{"x": int64(0)}
	first, err := EvalInt("x+1", env)
	if err != nil {
		t.Fatal(err)
	}
	env["x"] = first
	second, err := EvalInt("x+1", env)
	if err != nil {
		t.Fatal(err)
	}
	if first != 1 || second != 2 {
		t.Fatalf("ordered increments = %d then %d, want 1 then 2", first, second)
	}
}

func TestCheckSyntaxRejectsUnknownVar(t *testing.T) {
	if err := CheckSyntax("missing == 1", map[string]bool{"x": true}); err == nil {
		t.Fatal("expected unknown variable error")
	}
	if err := CheckSyntax("x == 1", map[string]bool{"x": true}); err != nil {
		t.Fatalf("known variable should pass: %v", err)
	}
}
