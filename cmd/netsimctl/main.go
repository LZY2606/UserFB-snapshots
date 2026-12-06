// Command netsimctl runs a batch of jobs against the real engine and prints
// JSON. It exists so tests can exercise the same Go implementation the server
// uses without binding a port (some sandboxes forbid local binding).
//
// Input:  {"jobs":[{"kind":"queue"|"apply"|"export", ...}]}
// Output: {"results":[...]} with one result per job, in order.
//
// All "apply"/"export" jobs in one batch share a Registry, which is what lets
// the isolation checks prove sessions have independent clocks.
package main

import (
	"bufio"
	"encoding/json"
	"fmt"
	"io"
	"os"

	"netsim/internal/engine"
)

type job struct {
	Kind    string             `json:"kind"`
	Session string             `json:"session"`
	Actions []engine.Action    `json:"actions"`
	Specs   []engine.EventSpec `json:"specs"`
	Until   int64              `json:"until"`
}

type result struct {
	Kind  string                 `json:"kind"`
	Order []engine.ExecutedEvent `json:"order,omitempty"`
	State json.RawMessage        `json:"state,omitempty"`
	Error string                 `json:"error,omitempty"`
}

func main() {
	in, err := io.ReadAll(bufio.NewReader(os.Stdin))
	if err != nil {
		fail(err)
	}
	var req struct {
		Jobs []job `json:"jobs"`
	}
	if err := json.Unmarshal(in, &req); err != nil {
		fail(fmt.Errorf("invalid job json: %w", err))
	}
	reg := engine.NewRegistry()
	results := make([]result, 0, len(req.Jobs))
	for i, j := range req.Jobs {
		res, err := run(reg, j)
		if err != nil {
			res = result{Kind: j.Kind, Error: fmt.Sprintf("job %d: %v", i, err)}
		}
		results = append(results, res)
	}
	out, err := json.Marshal(map[string]any{"results": results})
	if err != nil {
		fail(err)
	}
	os.Stdout.Write(out)
	os.Stdout.Write([]byte("\n"))
}

func run(reg *engine.Registry, j job) (result, error) {
	switch j.Kind {
	case "queue":
		order, err := engine.SimulateQueue(j.Specs, j.Until)
		if err != nil {
			return result{}, err
		}
		return result{Kind: "queue", Order: order}, nil
	case "apply":
		s, err := reg.Get(j.Session)
		if err != nil {
			return result{}, err
		}
		for i, a := range j.Actions {
			if _, err := s.Apply(a); err != nil {
				return result{}, fmt.Errorf("action %d (%s): %w", i, a.Op, err)
			}
		}
		return result{Kind: "apply", State: s.Marshal()}, nil
	case "export":
		s, err := reg.Get(j.Session)
		if err != nil {
			return result{}, err
		}
		return result{Kind: "export", State: s.Marshal()}, nil
	default:
		return result{}, fmt.Errorf("unknown job kind %q", j.Kind)
	}
}

func fail(err error) {
	_ = json.NewEncoder(os.Stdout).Encode(map[string]string{"fatal": err.Error()})
	os.Exit(1)
}
