package notebook

import (
	"encoding/json"
	"testing"
)

func TestStateJSONShapes(t *testing.T) {
	e := NewEngine()
	e.AddCell("a", "A", "1", "0")
	e.AddCell("b", "B", "a+1", "250")
	e.Run("b")
	b, err := json.Marshal(e.State())
	if err != nil {
		t.Fatal(err)
	}
	var doc map[string]any
	if err := json.Unmarshal(b, &doc); err != nil {
		t.Fatal(err)
	}
	cells, _ := doc["cells"].([]any)
	if len(cells) != 2 {
		t.Fatalf("cells %v", cells)
	}
	runs, _ := doc["runs"].([]any)
	if len(runs) != 1 {
		t.Fatalf("runs %v", runs)
	}
	run := runs[0].(map[string]any)
	for _, key := range []string{"id", "target", "targetVersion", "snapshot", "closure", "active", "obsolete", "cancelled"} {
		if _, ok := run[key]; !ok {
			t.Fatalf("run missing %s: %v", key, run)
		}
	}
	if run["obsolete"] != false || run["cancelled"] != false {
		t.Fatalf("fresh run flags: %v", run)
	}
	buckets, _ := doc["buckets"].([]any)
	if len(buckets) != 3 {
		t.Fatalf("buckets %v", buckets)
	}
}

func TestEmptyStateArrays(t *testing.T) {
	b, _ := json.Marshal(NewEngine().State())
	if string(b) == "" {
		t.Fatal("empty state")
	}
	var doc map[string]any
	json.Unmarshal(b, &doc)
	for _, k := range []string{"cells", "runs", "tasks", "order"} {
		if v, ok := doc[k].([]any); !ok || v == nil {
			t.Fatalf("%s should be an empty array: %v", k, doc[k])
		}
	}
}
