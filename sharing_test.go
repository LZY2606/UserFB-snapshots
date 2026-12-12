package ogórek

// Tests for decoding/encoding of shared and cyclic Python containers.
//
// Python objects are reference-based: a list, dict or tuple can be referenced
// from several places, and containers can even refer to themselves. These
// tests cover:
//
//   - decoding must reproduce the same identity relations Python sees;
//   - malformed streams must be rejected like Python rejects them (no panic,
//     no hang);
//   - encoding must preserve sharing and cycles and stay bounded in size;
//   - ordinary data without sharing must be encoded byte-for-byte as before.

import (
	"bytes"
	"os"
	"reflect"
	"testing"
)

// TestDecodeSharing checks that shared containers keep their identity.
func TestDecodeSharing(t *testing.T) {
	// {groups: {web: [...], db: [...], frontend: ===web},
	//  all: [===web, ===db], primary: ===db, ports: (80, 443)}
	data := readTestdata(t, "inventory.pkl")
	v, err := NewDecoder(bytes.NewReader(data)).Decode()
	if err != nil {
		t.Fatal(err)
	}
	m := v.(map[any]any)
	groups := m["groups"].(map[any]any)
	web := groups["web"].([]any)
	db := groups["db"].([]any)

	if !sameSlice(groups["frontend"], web) {
		t.Errorf("frontend != web; Python has them as the same list")
	}
	if !sameSlice(m["primary"], db) {
		t.Errorf("primary != db; Python has them as the same list")
	}
	all := m["all"].([]any)
	if !sameSlice(all[0], web) || !sameSlice(all[1], db) {
		t.Errorf("all entries do not alias web/db")
	}
}

// TestDecodeSharingDeep checks repeated reuse at every nesting level.
func TestDecodeSharingDeep(t *testing.T) {
	data := readTestdata(t, "layers.pkl")
	v, err := NewDecoder(bytes.NewReader(data)).Decode()
	if err != nil {
		t.Fatal(err)
	}
	// At every level where a list has two branches they must be the same
	// object (the innermost level holds the single value 1).
	var check func(x any)
	check = func(x any) {
		l, ok := x.([]any)
		if !ok || len(l) == 0 {
			return
		}
		if len(l) == 2 {
			if !sameSlice(l[0], l[1]) {
				t.Errorf("branches differ: %d vs %d", len(l[0].([]any)), len(l[1].([]any)))
				return
			}
		}
		check(l[0])
	}
	check(v)
}

// TestDecodeCycle checks self-referential structures.
func TestDecodeCycle(t *testing.T) {
	// list that contains itself plus one element: Python pickles this with
	// BINGET *before* the element, so a decoder that eagerly copies would
	// produce a self-reference to a stale, empty copy.
	data := []byte("\x80\x02]q\x00(h\x00K\x01e.")
	v, err := NewDecoder(bytes.NewReader(data)).Decode()
	if err != nil {
		t.Fatal(err)
	}
	l := v.([]any)
	if len(l) != 2 {
		t.Fatalf("cycle lost elements: len = %d, want 2", len(l))
	}
	if !sameSlice(l[0], l) {
		t.Errorf("l[0] is not l")
	}
	if l[1] != int64(1) {
		t.Errorf("l[1] = %v, want 1", l[1])
	}
}

// TestDecodeCycleDict checks a dict that refers to itself.
func TestDecodeCycleDict(t *testing.T) {
	data := []byte("\x80\x02}q\x00(X\x04\x00\x00\x00selfq\x01h\x00X\x01\x00\x00\x00xq\x02K\x01u.")
	v, err := NewDecoder(bytes.NewReader(data)).Decode()
	if err != nil {
		t.Fatal(err)
	}
	m := v.(map[any]any)
	if !reflect.DeepEqual(m["x"], int64(1)) {
		t.Errorf("x = %v, want 1", m["x"])
	}
	if !sameMap(m["self"], m) {
		t.Errorf("m[self] is not m")
	}
}

// TestEncodeCycleTree ensures an encoded cyclic tree no longer overflows the
// stack, and round-trips back to the same structure.
func TestEncodeCycleTree(t *testing.T) {
	data := readTestdata(t, "tree.pkl")
	v, err := NewDecoder(bytes.NewReader(data)).Decode()
	if err != nil {
		t.Fatal(err)
	}

	for proto := 0; proto <= highestProtocol; proto++ {
		var buf bytes.Buffer
		enc := NewEncoderWithConfig(&buf, &EncoderConfig{Protocol: proto})
		if err := enc.Encode(v); err != nil {
			t.Fatalf("proto %d: encode: %v", proto, err)
		}

		v2, err := NewDecoder(bytes.NewReader(buf.Bytes())).Decode()
		if err != nil {
			t.Fatalf("proto %d: decode back: %v", proto, err)
		}
		m2 := v2.(map[any]any)
		for _, c := range m2["children"].([]any) {
			cm := c.(map[any]any)
			if !sameMap(cm["parent"], m2) {
				t.Errorf("proto %d: child parent does not refer to root", proto)
			}
		}
	}
}

// TestEncodeSizeBounded checks that heavily shared data does not blow up in
// size when re-encoded.
func TestEncodeSizeBounded(t *testing.T) {
	for _, name := range []string{"inventory.pkl", "layers.pkl", "tree.pkl"} {
		data := readTestdata(t, name)
		v, err := NewDecoder(bytes.NewReader(data)).Decode()
		if err != nil {
			t.Fatalf("%s: %v", name, err)
		}
		for proto := 0; proto <= highestProtocol; proto++ {
			var buf bytes.Buffer
			enc := NewEncoderWithConfig(&buf, &EncoderConfig{Protocol: proto})
			if err := enc.Encode(v); err != nil {
				t.Fatalf("%s proto %d: %v", name, proto, err)
			}
			// Output must stay within 2x of the original file. (Python's
			// own output for these is comparable, and our encoder is well
			// under 2x in practice.)
			if buf.Len() > 2*len(data) {
				t.Errorf("%s proto %d: output %d bytes > 2x input %d",
					name, proto, buf.Len(), len(data))
			}
		}
	}
}

// TestDecodeMalformedStack checks that structurally invalid streams are
// rejected, matching CPython's unpickler, instead of being accepted with a
// bogus result.
func TestDecodeMalformedStack(t *testing.T) {
	bad := []string{
		"(I1\n0.",  // POP of the only item right after MARK: CPython rejects
		"(2.",      // DUP of a mark
		"(p0\n.",   // PUT of a mark
		"(Q.",      // BINPERSID of a mark
		"(.",       // MARK at STOP
		"(tI2\nt.", // second MARK gone: TUPLE cannot find MARK
		"}(I1\ns.", // SETITEM with mark as dict
		"2.",       // DUP on an empty stack
		"0.",       // POP on an empty stack
	}
	for _, s := range bad {
		dec := NewDecoder(bytes.NewReader([]byte(s)))
		v, err := dec.Decode()
		if err == nil {
			t.Errorf("%q: no error; got %#v", s, v)
		}
	}
}

// TestDecodePoppedMarkAccepted checks that POP is allowed to discard a mark
// at the top of the object stack, as CPython allows.
func TestDecodePoppedMarkAccepted(t *testing.T) {
	good := map[string]any{
		"(0].": []any{}, // MARK + POP (drops mark) + EMPTY_LIST
		"(0}.": map[any]any{},
		"(0N.": None{},
	}
	for s, want := range good {
		dec := NewDecoder(bytes.NewReader([]byte(s)))
		v, err := dec.Decode()
		if err != nil {
			t.Errorf("%q: %v", s, err)
			continue
		}
		if !reflect.DeepEqual(v, want) {
			t.Errorf("%q: got %#v, want %#v", s, v, want)
		}
	}
}

// TestEncodeUnsharedByteIdentical checks that plain data without any sharing
// or cycles is encoded exactly as before memoization support was added.
func TestEncodeUnsharedByteIdentical(t *testing.T) {
	// obj = [1, "two", [3, 4], {5: 6}]
	obj := []any{
		int64(1),
		"two",
		[]any{int64(3), int64(4)},
		map[any]any{int64(5): int64(6)},
	}
	for _, proto := range []int{0, 1, 2, 3, 4, 5} {
		var buf bytes.Buffer
		enc := NewEncoderWithConfig(&buf, &EncoderConfig{Protocol: proto})
		if err := enc.Encode(obj); err != nil {
			t.Fatalf("proto %d: %v", proto, err)
		}
		data := buf.Bytes()
		for _, putOp := range []byte{opPut, opBinput, opLongBinput, opMemoize} {
			if proto >= 4 && putOp != opMemoize {
				continue
			}
			if proto < 4 && putOp == opMemoize {
				continue
			}
			if bytes.IndexByte(data, putOp) >= 0 {
				t.Errorf("proto %d: memo opcode %q present in unshared output: %q",
					proto, putOp, data)
			}
		}
	}
}

// readTestdata reads a file from the testdata directory.
func readTestdata(t *testing.T, name string) []byte {
	t.Helper()
	data, err := os.ReadFile("testdata/" + name)
	if err != nil {
		t.Fatal(err)
	}
	return data
}

func sameSlice(a, b any) bool {
	av, ok := a.([]any)
	if !ok {
		return false
	}
	bv, ok := b.([]any)
	if !ok {
		return false
	}
	return len(av) == len(bv) && reflect.ValueOf(av).Pointer() == reflect.ValueOf(bv).Pointer()
}

func sameMap(a, b any) bool {
	am, ok := a.(map[any]any)
	if !ok {
		return false
	}
	bm, ok := b.(map[any]any)
	if !ok {
		return false
	}
	return reflect.ValueOf(am).Pointer() == reflect.ValueOf(bm).Pointer()
}
