package service_test

import (
	"encoding/json"
	"testing"

	"component-tree/internal/evaluate"
	"component-tree/internal/selection"
	"component-tree/internal/service"
	"component-tree/internal/tree"
)

// 重新打开：快照恢复移动后的父边与显式意图；未在快照中的后端节点保持未加载。
func TestRestoreSnapshotKeepsMoveAndIntents(t *testing.T) {
	svc := service.New()
	must(t, svc, service.Request{Op: "seed-demo"})
	must(t, svc, service.Request{Op: "load", ParentID: "shared"})
	must(t, svc, service.Request{Op: "move", NodeID: "nav", NewParent: "shared"})
	must(t, svc, service.Request{Op: "intent", NodeID: "shared", Intent: "include"})
	must(t, svc, service.Request{Op: "intent", NodeID: "nav", Intent: "exclude"})

	out, err := svc.Handle(service.Request{Op: "export"})
	if err != nil {
		t.Fatal(err)
	}
	// 经 JSON 往返，模拟客户端把导出文档落盘再读回。
	b, err := json.Marshal(out)
	if err != nil {
		t.Fatal(err)
	}
	var persisted struct {
		Schema  int               `json:"schema"`
		Intents map[string]string `json:"intents"`
		Nodes   []tree.Node       `json:"knownNodes"`
	}
	if err := json.Unmarshal(b, &persisted); err != nil {
		t.Fatal(err)
	}

	// 全新服务（新进程）：先有同样的后端种子基线，再恢复快照。
	fresh := service.New()
	must(t, fresh, service.Request{Op: "seed-demo"})
	must(t, fresh, service.Request{
		Op: "restore-snapshot", Intents: persisted.Intents, Nodes: persisted.Nodes,
	})

	view, err := fresh.Handle(service.Request{Op: "view", NodeID: "nav"})
	if err != nil {
		t.Fatal(err)
	}
	nv := view.(evaluate.NodeView)
	if nv.Node.ParentID != "shared" {
		t.Fatalf("nav parent after reopen = %q, want shared", nv.Node.ParentID)
	}
	if nv.Effective != selection.Exclude.String() {
		t.Fatalf("nav effective after reopen = %q, want exclude", nv.Effective)
	}

	shared := must(t, fresh, service.Request{Op: "view", NodeID: "shared"}).(evaluate.NodeView)
	if shared.State != evaluate.Partial {
		t.Fatalf("shared after reopen = %q, want partial", shared.State)
	}

	// 未在快照中揭示的 profile 子孙仍是未知范围，不会因重开被枚举。
	must(t, fresh, service.Request{Op: "intent", NodeID: "settings", Intent: "include"})
	settings := must(t, fresh, service.Request{Op: "view", NodeID: "settings"}).(evaluate.NodeView)
	if settings.State != evaluate.Unknown {
		t.Fatalf("settings after reopen = %q, want unknown", settings.State)
	}
}

func must(t *testing.T, svc *service.Service, req service.Request) any {
	t.Helper()
	out, err := svc.Handle(req)
	if err != nil {
		t.Fatalf("op %s: %v", req.Op, err)
	}
	return out
}
