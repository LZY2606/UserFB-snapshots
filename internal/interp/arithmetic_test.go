package interp

import "testing"

// TestSignedArithmetic 验证有符号整数的正常负数运算不会被溢出检查误伤，
// 同时边界溢出仍被捕获。
func TestSignedArithmetic(t *testing.T) {
	cases := []struct {
		expr string
		want string
	}{
		{"-5 + -3", "-8"},
		{"-5 - 3", "-8"},
		{"3 - 10", "-7"},
		{"-5 * 6", "-30"},
		{"-7 / 2", "-3"},
		{"-7 % 2", "-1"},
		{"9223372036854775807 + 0", "9223372036854775807"},
		{"0 - 9223372036854775807 - 1", "-9223372036854775808"},
	}
	for _, tc := range cases {
		src := "fn f() { return " + tc.expr + "; }\nprint(f());\n"
		vm, err := NewVM(src)
		if err != nil {
			t.Fatalf("%s 编译失败: %v", tc.expr, err)
		}
		out, err := runToEnd(t, vm)
		if err != nil {
			t.Fatalf("%s 运行失败: %v", tc.expr, err)
		}
		if out[0] != tc.want {
			t.Errorf("%s 期望 %s，实际 %s", tc.expr, tc.want, out[0])
		}
	}

	overflow := []string{
		"fn f() { let a = 9223372036854775807; return a + 1; }\nprint(f());\n",
		"fn f() { let a = -9223372036854775807 - 1; return a - 1; }\nprint(f());\n",
		"fn f() { return 9223372036854775807 - -1; }\nprint(f());\n",
	}
	for _, src := range overflow {
		vm, err := NewVM(src)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := runToEnd(t, vm); err == nil {
			t.Errorf("以下源码应当报溢出：%s", src)
		}
	}
}
