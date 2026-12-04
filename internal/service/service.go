// Package service wraps the model with the application API used by both the
// HTTP server and the stdio JSON-RPC driver (tests and scripting).
package service

import (
	"encoding/json"
	"fmt"
	"os"
	"sync"

	"componenttree/internal/model"
)

// NodeView is a node plus its computed effective intent and display state.
type NodeView struct {
	model.Node
	EffectiveIntent model.Intent `json:"effectiveIntent"`
	State           model.State  `json:"state"`
}

// StateResponse is the full tree state pushed to / fetched by the browser.
type StateResponse struct {
	Roots   []string                `json:"roots"`
	Nodes   map[string]NodeView     `json:"nodes"`
	Pending []model.PendingReply    `json:"pending"`
	Export  model.ExportedSelection `json:"export"`
}

// Service is the thread-safe application facade.
type Service struct {
	mu sync.Mutex
	m  *model.Model
}

// New creates a service over an empty model.
func New() *Service { return &Service{m: model.New()} }

// FromModel wraps an existing model (used by restore).
func FromModel(m *model.Model) *Service { return &Service{m: m} }

// State builds a full view.
func (s *Service) State() StateResponse {
	s.mu.Lock()
	defer s.mu.Unlock()
	resp := StateResponse{
		Roots:   s.m.RootIDs(),
		Nodes:   map[string]NodeView{},
		Pending: s.m.PendingList(),
		Export:  s.m.Export(),
	}
	// Never emit null collections over JSON; browsers expect iterables.
	if resp.Roots == nil {
		resp.Roots = []string{}
	}
	if resp.Pending == nil {
		resp.Pending = []model.PendingReply{}
	}
	for id := range s.snapshotNodeIDs() {
		n, _ := s.m.Get(id)
		eff, _ := s.m.EffectiveIntent(id)
		st, _ := s.m.EffectiveState(id)
		resp.Nodes[id] = NodeView{Node: *n, EffectiveIntent: eff, State: st}
	}
	return resp
}

func (s *Service) snapshotNodeIDs() map[string]struct{} {
	ids := map[string]struct{}{}
	for _, id := range s.m.RootIDs() {
		var walk func(string)
		walk = func(x string) {
			ids[x] = struct{}{}
			kids, _ := s.m.Children(x)
			for _, k := range kids {
				walk(k)
			}
		}
		walk(id)
	}
	return ids
}

// Expand requests a held child-load reply for a node.
func (s *Service) Expand(nodeID string) (token string, relVersion int, err error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	n, err := s.m.Get(nodeID)
	if err != nil {
		return "", 0, err
	}
	tok, err := s.m.RequestChildren(nodeID)
	if err != nil {
		return "", 0, err
	}
	return tok, n.RelVersion, nil
}

// Resolve supplies payload data to a held reply without attaching it.
func (s *Service) Resolve(token string, specs []model.ChildSpec) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.m.ResolveChildren(token, specs)
}

// Release attaches a held reply; returns whether it was accepted as current.
func (s *Service) Release(token string) (bool, string, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	attached, err := s.m.ReleasePending(token)
	status := "released"
	if !attached && err == nil {
		status = "invalidated"
	}
	return attached, status, err
}

// Reject discards a held reply.
func (s *Service) Reject(token string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.m.RejectPending(token)
}

// SetIntent changes a node's explicit intent (include/exclude/inherit).
func (s *Service) SetIntent(nodeID string, intent model.Intent) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.m.SetIntent(nodeID, intent)
}

// Move reparents a node; explicit intents stay with the node.
func (s *Service) Move(nodeID, newParentID string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.m.Move(nodeID, newParentID)
}

// AddRoot / AddChild are used by the demo seeder and custom scenarios.
func (s *Service) AddRoot(id, name, kind string, hasChildren bool) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	_, err := s.m.AddRoot(id, name, kind, hasChildren)
	return err
}

func (s *Service) AddChild(parentID, id, name, kind string, hasChildren bool) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	_, err := s.m.AddChild(parentID, id, name, kind, hasChildren)
	return err
}

// MarkLoaded marks a subtree loaded.
func (s *Service) MarkLoaded(id string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.m.MarkLoaded(id)
}

// Export returns the intent + known-member export.
func (s *Service) Export() model.ExportedSelection {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.m.Export()
}

// Save persists the snapshot to path; Load restores one. These demonstrate
// reopen: expanded nodes are recomputed from the original intents.
func (s *Service) Save(path string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	data, err := json.MarshalIndent(s.m.Snapshot(), "", "  ")
	if err != nil {
		return err
	}
	return os.WriteFile(path, data, 0o644)
}

func (s *Service) Load(path string) error {
	data, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	var snap model.Snapshot
	if err := json.Unmarshal(data, &snap); err != nil {
		return err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.m = model.Restore(snap)
	return nil
}

// Snapshot / Restore expose raw persistence for the stdio driver.
func (s *Service) Snapshot() model.Snapshot {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.m.Snapshot()
}

func (s *Service) Restore(snap model.Snapshot) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.m = model.Restore(snap)
}

// SeedDemo builds (or resets to) the canonical component hierarchy used by the
// browser demo and the normal/counterexample/recovery checks.
func (s *Service) SeedDemo() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.m = model.New()
	m := s.m
	if _, err := m.AddRoot("p", "PaymentModule", "module", true); err != nil {
		return err
	}
	if _, err := m.AddRoot("q", "QueryModule", "module", true); err != nil {
		return err
	}
	// p's children start unloaded; x is a known component under p that will be
	// moved to q during the recovery scenario.
	if _, err := m.AddChild("p", "x", "CheckoutService", "service", false); err != nil {
		return err
	}
	if _, err := m.AddRoot("r", "ReportingModule", "module", false); err != nil {
		return err
	}
	return nil
}

// Request is one JSON-RPC-ish call on stdio or HTTP.
type Request struct {
	Method string          `json:"method"`
	Params json.RawMessage `json:"params"`
}

// Dispatch executes a request and returns a JSON-able result.
func (s *Service) Dispatch(req Request) (any, error) {
	var p map[string]any
	if len(req.Params) > 0 {
		if err := json.Unmarshal(req.Params, &p); err != nil {
			return nil, fmt.Errorf("bad params: %w", err)
		}
	}
	str := func(k string) string {
		if v, ok := p[k].(string); ok {
			return v
		}
		return ""
	}
	switch req.Method {
	case "state":
		return s.State(), nil
	case "seed":
		return nil, s.SeedDemo()
	case "expand":
		tok, rel, err := s.Expand(str("nodeId"))
		return map[string]any{"token": tok, "relVersion": rel}, err
	case "resolve":
		var specs []model.ChildSpec
		if err := json.Unmarshal(req.Params, &struct {
			Specs *[]model.ChildSpec `json:"specs"`
		}{Specs: &specs}); err != nil {
			return nil, err
		}
		return nil, s.Resolve(str("token"), specs)
	case "release":
		attached, status, err := s.Release(str("token"))
		return map[string]any{"attached": attached, "status": status}, err
	case "reject":
		return nil, s.Reject(str("token"))
	case "setIntent":
		return nil, s.SetIntent(str("nodeId"), model.Intent(str("intent")))
	case "move":
		return nil, s.Move(str("nodeId"), str("newParentId"))
	case "addRoot":
		return nil, s.AddRoot(str("id"), str("name"), str("kind"), p["hasChildren"] == true)
	case "addChild":
		return nil, s.AddChild(str("parentId"), str("id"), str("name"), str("kind"), p["hasChildren"] == true)
	case "markLoaded":
		return nil, s.MarkLoaded(str("nodeId"))
	case "export":
		return s.Export(), nil
	case "save":
		return nil, s.Save(str("path"))
	case "load":
		return nil, s.Load(str("path"))
	case "snapshot":
		return s.Snapshot(), nil
	case "restore":
		var snap model.Snapshot
		if err := json.Unmarshal(req.Params, &snap); err != nil {
			return nil, err
		}
		s.Restore(snap)
		return map[string]any{"ok": true}, nil
	default:
		return nil, fmt.Errorf("unknown method: %s", req.Method)
	}
}
