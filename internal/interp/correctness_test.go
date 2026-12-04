package interp

import "testing"

func TestGlobalLetVisibleInFunction(t *testing.T) {
	src := `
let factor = 10;
fn scale(x) {
  return x * factor;
}
print(scale(4));
`
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	out, err := runToEnd(t, vm)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 1 || out[0] != "40" {
		t.Fatalf("函数应能引用全局 let，期望 40，实际 %v", out)
	}
}

func TestSignedMultiplicationOverflow(t *testing.T) {
	// 3037000500^2 超过 maxInt64 但高 32 位仍可能非零；有符号检查必须报错。
	src := "fn f() { let a = 3037000500; return a * a; }\nprint(f());\n"
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := runToEnd(t, vm); err == nil {
		t.Fatal("有符号乘法溢出应当报错")
	}
	// 边界不溢出：46340 * 46340 = 2147395600，远在范围内。
	ok := "fn g() { let a = 46340; return a * a; }\nprint(g());\n"
	vm2, err := NewVM(ok)
	if err != nil {
		t.Fatal(err)
	}
	out, err := runToEnd(t, vm2)
	if err != nil {
		t.Fatal(err)
	}
	if out[0] != "2147395600" {
		t.Fatalf("非溢出乘法结果错误：%v", out)
	}
}

func TestClosureConditionIsRuntimeError(t *testing.T) {
	src := `
fn g() { return 1; }
fn f() {
  if (g) {
    return 9;
  }
  return 0;
}
print(f());
`
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := runToEnd(t, vm); err == nil {
		t.Fatal("闭包作为 if 条件应产生运行期错误")
	}
	if vm.Status() != StatusError {
		t.Fatalf("期望 error 状态，实际 %s", vm.Status())
	}
}

func TestMinInt64UnaryOverflow(t *testing.T) {
	src := "fn f() { let m = 0 - 9223372036854775807 - 1; return -m; }\nprint(f());\n"
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := runToEnd(t, vm); err == nil {
		t.Fatal("对 minInt64 取负应当报溢出错误")
	}
}

func TestComparisonAndBooleanOps(t *testing.T) {
	// 当前语言没有 &&/||，用嵌套 if 表达“逻辑与”。
	src := `
fn f(a) {
  if (!(a == 0)) {
    if (1 < 2) {
      return 1;
    }
  }
  return 0;
}
print(f(5));
print(f(0));
`
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	out, err := runToEnd(t, vm)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 2 || out[0] != "1" || out[1] != "0" {
		t.Fatalf("比较与逻辑非结果错误：%v", out)
	}
}
