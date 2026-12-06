// Package layout models a keyboard layout as a finite state table and
// provides validation, simulation and stable-identity helpers.
package layout

import (
	"encoding/json"
	"fmt"
	"sort"
)

const (
	LayerBase  = "base"
	LayerShift = "shift"
	KindRoot   = "root"
	KindPrefix = "prefix"
)

// Key is a physical key shown on the simulated keyboard. Shift is the label /
// text produced on the Shift layer.
type Key struct {
	ID    string `json:"id"`
	Base  string `json:"base"`
	Shift string `json:"shift"`
	Kind  string `json:"kind,omitempty"` // "letter" or "dead"
}

// Edge is one transition out of a state. Layer is "base" or "shift".
type Edge struct {
	Key    string `json:"key"`
	Layer  string `json:"layer"`
	To     string `json:"to"`
	Output string `json:"output"`
}

// State is a node of the state table. Root and prefix states share the same
// shape; Kind tells them apart. Fallback is only meaningful for prefix states:
// it is printed when an ordinary key has no edge in this state.
type State struct {
	ID       string `json:"id"`
	Name     string `json:"name"`
	Kind     string `json:"kind"`
	Fallback string `json:"fallback,omitempty"`
	Edges    []Edge `json:"edges"`
}

// Layout is the serialized form saved and reloaded byte-for-byte by the service.
type Layout struct {
	Schema    int     `json:"schema"`
	ID        string  `json:"id"`
	Name      string  `json:"name"`
	RootState string  `json:"rootState"`
	Keys      []Key   `json:"keys"`
	States    []State `json:"states"`
}

// State returns the state with the given id, or nil.
func (l *Layout) State(id string) *State {
	for i := range l.States {
		if l.States[i].ID == id {
			return &l.States[i]
		}
	}
	return nil
}

// Key returns the key definition with the given id, or nil.
func (l *Layout) Key(id string) *Key {
	for i := range l.Keys {
		if l.Keys[i].ID == id {
			return &l.Keys[i]
		}
	}
	return nil
}

// Root returns the root state, or nil.
func (l *Layout) Root() *State {
	return l.State(l.RootState)
}

// Edge returns the edge for a key on a layer, or nil.
func (s *State) Edge(key, layer string) *Edge {
	if s == nil {
		return nil
	}
	for i := range s.Edges {
		if s.Edges[i].Key == key && s.Edges[i].Layer == layer {
			return &s.Edges[i]
		}
	}
	return nil
}

// KeyText returns the text for a key on the requested layer. Shift falls back
// to Base when the key has no shifted label.
func KeyText(k *Key, layer string) string {
	if k == nil {
		return ""
	}
	if layer == LayerShift && k.Shift != "" {
		return k.Shift
	}
	return k.Base
}

// Clone deep-copies a layout. State ids and edge identities are preserved.
func (l *Layout) Clone() *Layout {
	b, err := json.Marshal(l)
	if err != nil {
		panic(fmt.Sprintf("layout clone: %v", err))
	}
	var out Layout
	if err := json.Unmarshal(b, &out); err != nil {
		panic(fmt.Sprintf("layout clone: %v", err))
	}
	return &out
}

// StateIdentities returns sorted state ids; these must never change across save
// and reopen.
func StateIdentities(l *Layout) []string {
	ids := make([]string, 0, len(l.States))
	for _, s := range l.States {
		ids = append(ids, s.ID)
	}
	sort.Strings(ids)
	return ids
}
