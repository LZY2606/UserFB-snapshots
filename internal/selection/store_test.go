package selection_test

import (
	"encoding/json"
	"testing"

	"component-tree/internal/selection"
)

func TestEffectiveInheritanceNearestWins(t *testing.T) {
	intents := map[string]selection.Intent{
		"p": selection.Include,
		"a": selection.Exclude,
	}
	// 根在前、节点在末。
	// p 的直接子节点 b 未表态：继承 p 的 include。
	if got := selection.Effective([]string{"p", "b"}, intents); got != selection.Include {
		t.Fatalf("b effective = %v, want include inherited from p", got)
	}
	// a 自身显式 exclude，压过祖先 p 的 include。
	if got := selection.Effective([]string{"p", "a"}, intents); got != selection.Exclude {
		t.Fatalf("a effective = %v, want explicit exclude", got)
	}
	// a 的子孙 c 链上最近的显式记录是 a 的 exclude。
	if got := selection.Effective([]string{"p", "a", "c"}, intents); got != selection.Exclude {
		t.Fatalf("c effective = %v, want exclude inherited from nearest explicit ancestor a", got)
	}
	if got := selection.Effective([]string{"x"}, intents); got != selection.Unspecified {
		t.Fatalf("x effective = %v, want unspecified", got)
	}
}

func TestStoreJSONRoundTrip(t *testing.T) {
	s := selection.NewStore()
	_ = s.Set("p", selection.Include)
	_ = s.Set("a", selection.Exclude)
	data, err := json.Marshal(s)
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	var got selection.Store
	if err := json.Unmarshal(data, &got); err != nil {
		t.Fatalf("unmarshal: %v", err)
	}
	if got.Explicit("p") != selection.Include || got.Explicit("a") != selection.Exclude {
		t.Fatalf("restored intents mismatch: p=%v a=%v", got.Explicit("p"), got.Explicit("a"))
	}
}

func TestSetUnspecifiedDeletesRecord(t *testing.T) {
	s := selection.NewStore()
	_ = s.Set("p", selection.Include)
	_ = s.Set("p", selection.Unspecified)
	if s.Explicit("p") != selection.Unspecified {
		t.Fatal("unspecified must delete the explicit record")
	}
}
